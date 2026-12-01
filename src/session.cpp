#include "session.hpp"

#include <algorithm>
#include <atomic>
#include <bit>

namespace e1682 {
namespace {
constexpr auto connected = L"已连接 / Connected";
constexpr auto restartPending = L"已发送网络设置，等待重启 / Network settings sent, restart required";

bool matchesBoard(const Info& expected, const Info& received, const Mac& mac) {
    return expected.id == received.id && expected.hardware == received.hardware &&
           expected.firmware == received.firmware && received.network.mac == mac;
}

bool needsAlias(const Target& target) {
    if (!target.adapter.binding.index || !target.subnet.prefix) return false;
    const auto& adapter = target.adapter;
    const auto mask = prefixMask(adapter.prefix);
    return (target.endpoint.ip & mask) != (adapter.binding.source & mask) &&
           !specificRoute(target.endpoint.ip, adapter.binding.index);
}
}

Session::Session(bool elevated, std::function<void()> notify)
    : elevated_(elevated), notify_(std::move(notify)),
      thread_([this](std::stop_token stop) { run(stop); }) {}

Session::~Session() {
    stopScan();
    if (scanner_.joinable()) scanner_.join();
    thread_.request_stop();
    cancel();
    signal_.notify_all();
    thread_.join();
}
void Session::submit(Job job) {
    {
        std::scoped_lock lock(mutex_);
        job_ = std::move(job);
    }
    signal_.notify_one();
}
void Session::cancel() {
    {
        std::scoped_lock lock(mutex_);
        job_.reset();
        cancel_.request_stop();
    }
    signal_.notify_all();
}
std::deque<Event> Session::drain() {
    std::deque<Event> out;
    std::scoped_lock lock(mutex_);
    out.swap(events_);
    return out;
}
void Session::emit(Event event) {
    {
        std::scoped_lock lock(mutex_);
        events_.push_back(std::move(event));
    }
    notify_();
}
void Session::state(Phase phase, std::wstring text) {
    Event event{};
    event.kind = EventKind::state;
    event.phase = phase;
    event.text = std::move(text);
    emit(std::move(event));
}
void Session::snapshot(const Info& info) {
    last_ = info;
    Event event{};
    event.kind = EventKind::snapshot;
    event.info = info;
    emit(std::move(event));
}
void Session::pendingEvent() {
    Event event{};
    event.kind = EventKind::networkPending;
    event.previous = previous_;
    event.pending = pending_;
    emit(std::move(event));
}
void Session::disconnect() {
    connection_.close();
    lease_.release();
    online_ = false;
    { std::scoped_lock lock(endpointMutex_); reserved_.clear(); }
    last_.reset();
}
void Session::fail(const std::wstring& message) {
    disconnect();
    state(Phase::offline, message);
}

void Session::run(std::stop_token stop) {
    while (!stop.stop_requested()) {
        std::optional<Job> job;
        std::stop_token operation;
        {
            std::unique_lock lock(mutex_);
            signal_.wait_for(lock, stop, online_ ? 1s : 24h,
                             [&] { return job_.has_value() || cancel_.stop_requested(); });
            if (stop.stop_requested()) break;
            if (cancel_.stop_requested()) {
                cancel_ = std::stop_source{};
                lock.unlock();
                disconnect();
                state(Phase::offline, L"已断开或取消 / Disconnected or cancelled");
                continue;
            }
            job.swap(job_);
            operation = cancel_.get_token();
        }
        try {
            if (job) execute(*job, operation);
            else if (online_) {
                lease_.renew();
                snapshot(connection_.info(operation));
            }
        } catch (const Cancelled&) {
            disconnect();
        } catch (const Failure& error) {
            auto message = error.message;

            fail(message);
        } catch (const std::exception&) {
            fail(L"发生内部错误 / Internal error");
        }
    }
    disconnect();
}
void Session::open(const Target& target, std::stop_token stop) {
    connection_.close();
    lease_.release();
    reserve(target.endpoint, false, stop);
    binding_ = target.adapter.binding;
    if (needsAlias(target)) {
        if (!elevated_)
            throw Failure{L"请打开跨网段窗口，或检查路由 / Open the cross-subnet window or check routing"};
        binding_ = lease_.acquire(target.adapter, target.subnet, target.endpoint.ip, stop);
    }
    connection_.open(target.endpoint, binding_, stop);
}
std::vector<Subnet> recommendedSubnets(Ip local) {
    std::vector<Subnet> ranges{{0xc0a80000, 24}, {0xc0a80100, 24}};
    if (ranges[1].contains(local)) std::swap(ranges[0], ranges[1]);
    return ranges;
}

void Session::reserve(Endpoint endpoint, bool additional, std::stop_token stop) {
    std::unique_lock lock(endpointMutex_);
    if (!additional) reserved_.clear();
    reserved_.insert(endpoint.ip);
    if (!endpointFree_.wait(lock, stop, [&] { return !probing_.contains(endpoint.ip); }))
        throw Cancelled{};
}

void Session::stopScan() { scanner_.request_stop(); }

void Session::startScan(Adapter adapter, std::uint16_t port, std::vector<Subnet> ranges) {
    // The UI starts another scan only after receiving the preceding final event.
    scanner_ = std::jthread([this, adapter, port, ranges = std::move(ranges)](std::stop_token stop) {
        ScanProgress progress;
        for (auto subnet : ranges) progress.total += subnet.last() - subnet.first() + 1;
        std::mutex reportMutex;
        auto report = [&] {
            Event event{};
            event.kind = EventKind::progress;
            event.progress = progress;
            emit(std::move(event));
        };
        report();
        std::mutex pacing;
        auto nextStart = Clock::now();
        for (auto subnet : ranges) {
            if (stop.stop_requested()) break;
            Binding binding = adapter.binding;
            TemporaryAddress lease;
            try {
                if (needsAlias({{subnet.first(), port}, adapter, subnet})) {
                    if (!elevated_) throw Failure{L"需要跨网段窗口 / Open Cross-subnet"};
                    binding = lease.acquire(adapter, subnet, 0, stop);
                }
            } catch (const Cancelled&) {
                break;
            } catch (const Failure& error) {
                progress.skipped.emplace_back(subnet, error.message);
                continue;
            }
            std::atomic<Ip> next{subnet.first()};
            std::vector<std::jthread> probes;
            for (int i = 0; i < 16; ++i) {
                probes.emplace_back([&, stop] {
                    while (!stop.stop_requested()) {
                        const auto ip = next.fetch_add(1);
                        if (ip > subnet.last()) return;
                        bool claimed = false;
                        std::optional<Info> found;
                        try {
                            if (ip != binding.source && ip != adapter.binding.source) {
                                {
                                    std::unique_lock slot(pacing);
                                    pause(stop, std::chrono::ceil<std::chrono::milliseconds>(nextStart - Clock::now()));
                                    std::scoped_lock lock(endpointMutex_);
                                    if (!reserved_.contains(ip)) {
                                        probing_.insert(ip);
                                        claimed = true;
                                        nextStart = Clock::now() + 42ms;
                                    }
                                }
                                if (claimed) {
                                    Connection probe;
                                    probe.open({ip, port}, binding, stop, 650ms);
                                    auto info = probe.info(stop, 750ms);
                                    if (info.network.endpoint == Endpoint{ip, port} && probe.echo(stop))
                                        found = info;
                                }
                            }
                        } catch (const Cancelled&) {
                            // Release the reservation before waking a waiting device session.
                        } catch (const Failure&) {
                            // Offline addresses and other TCP services are ordinary misses.
                        }
                        if (claimed) {
                            std::scoped_lock lock(endpointMutex_);
                            probing_.erase(ip);
                            endpointFree_.notify_all();
                        }
                        if (stop.stop_requested()) return;
                        std::scoped_lock lock(reportMutex);
                        if (found) {
                            Event hit{};
                            hit.kind = EventKind::hit;
                            hit.hit = Hit{{{ip, port}, adapter, subnet}, *found};
                            emit(std::move(hit));
                            ++progress.found;
                        }
                        ++progress.checked;
                        report();
                    }
                });
            }
            probes.clear();
        }
        progress.finished = true;
        progress.stopped = stop.stop_requested();
        report();
    });
}

void Session::finishRestart(std::stop_token stop) {
    const auto before = *last_;
    Target target = active_;
    if (pending_) {
        target.endpoint = pending_->endpoint;
        if (target.adapter.binding.index && !target.subnet.contains(target.endpoint.ip)) {
            const auto prefix = std::clamp(static_cast<unsigned>(std::popcount(pending_->mask)), 24u, 30u);
            target.subnet = {target.endpoint.ip & prefixMask(prefix), prefix};
        }
    }
    reserve(target.endpoint, true, stop);
    state(Phase::restarting, L"设备正在重启 / Device restarting");
    connection_.restart(stop);
    online_ = false;
    pause(stop, 5s);
    std::wstring lastFailure;
    const auto deadline = Clock::now() + 15s;
    while (Clock::now() < deadline) {
        try {
            open(target, stop);
            auto info = connection_.info(stop);
            if (matchesBoard(before, info, pending_ ? pending_->mac : before.network.mac) &&
                info.boot != before.boot && (!pending_ || info.network == *pending_)) {
                online_ = true;
                active_ = target;
                pending_.reset();
                previous_.reset();
                pendingBoard_.reset();
                pendingEvent();
                snapshot(info);
                state(Phase::ready, L"重启后读回已验证 / Readback verified after restart");
                return;
            }
            lastFailure = L"重连后身份或配置不符 / Identity or settings mismatch";
        } catch (const Failure& error) {
            lastFailure = error.message;
        }
        connection_.close();
        pause(stop, 600ms);
    }
    throw Failure{lastFailure.empty() ? L"重启验证超时 / Restart verification timed out" : lastFailure};
}
void Session::execute(const Job& job, std::stop_token stop) {
    if (job.action == Action::connect) {
        disconnect();
        state(Phase::busy, L"正在连接 / Connecting");
        // The board accepts one effective client. Give its previous probe or
        // user session time to close before starting another handshake.
        Info info;
        for (unsigned attempt = 0; ; ++attempt) {
            pause(stop, attempt == 0 ? 250ms : 650ms);
            try {
                open(job.target, stop);
                info = connection_.info(stop);
                break;
            } catch (const Failure&) {
                connection_.close();
                if (attempt == 2) throw;
            }
        }
        active_ = job.target;
        online_ = true;
        snapshot(info);
        if (pending_ && pendingBoard_ && job.target.endpoint == pending_->endpoint &&
            matchesBoard(*pendingBoard_, info, pending_->mac) &&
            info.boot != pendingBoard_->boot && info.network == *pending_) {
            pending_.reset();
            previous_.reset();
            pendingBoard_.reset();
            pendingEvent();
            state(Phase::ready, L"新地址读回已验证 / New endpoint verified");
        } else if (pending_ && pendingBoard_ &&
                   !matchesBoard(*pendingBoard_, info, pendingBoard_->network.mac)) {
            state(Phase::restartPending, L"另一台板卡的变更待验证 / Another board has pending settings");
        } else {
            state(pending_ ? Phase::restartPending : Phase::ready,
                  pending_ ? restartPending : connected);
        }
        return;
    }
    if (!online_ || !last_) throw Failure{L"请先连接设备 / Connect to the device first"};
    lease_.renew();
    if (job.action == Action::refresh) {
        snapshot(connection_.info(stop));
        return;
    }
    if (job.action == Action::restart) {
        if (pendingBoard_ && !matchesBoard(*pendingBoard_, *last_, pendingBoard_->network.mac)) {
            state(Phase::restartPending, L"请连接原板卡后重启 / Connect to the original board before restarting");
            return;
        }
        finishRestart(stop);
        return;
    }
    if (pending_) {
        state(Phase::restartPending, restartPending);
        return;
    }
    state(Phase::busy, L"正在应用设置 / Applying settings");
    if (job.action == Action::range || job.action == Action::rate) {
        snapshot(connection_.applyAdc(job.action == Action::range, job.value, stop));
        state(Phase::ready, L"已应用并发送上电保存 / Applied and sent for startup save");
        return;
    }
    const auto current = connection_.info(stop);
    auto desired = job.network;
    if (!job.macUnlocked) desired.mac = current.network.mac;
    if (!validNetwork(desired)) {
        state(Phase::ready, L"网络参数无效 / Invalid network settings");
        return;
    }
    if (desired == current.network) {
        state(Phase::ready, L"网络参数已是当前值 / Network settings already match");
        return;
    }
    if (desired.endpoint.ip != current.network.endpoint.ip &&
        occupiedOnLink(desired.endpoint.ip, binding_, current.network.mac)) {
        state(Phase::ready, L"目标 IP 已被使用 / Target IP is already in use");
        return;
    }
    reserve(desired.endpoint, true, stop);
    previous_ = current.network;
    pendingBoard_ = current;
    pending_ = desired;
    pendingEvent();
    connection_.send(networkCommand(desired), stop);
    pause(stop, 800ms);
    state(Phase::restartPending, restartPending);
}
}
