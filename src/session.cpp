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
    canWrite_ = false;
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
            if (pending_)
                message += L"。请检查新旧地址 / Check both endpoints";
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
    binding_ = target.adapter.binding;
    if (needsAlias(target)) {
        if (!elevated_)
            throw Failure{L"请打开跨网段窗口，或检查路由 / Open the cross-subnet window or check routing"};
        binding_ = lease_.acquire(target.adapter, target.subnet, target.endpoint.ip, stop);
    }
    connection_.open(target.endpoint, binding_, stop);
}
void Session::scan(const Target& target, std::stop_token stop) {
    Binding binding = target.adapter.binding;
    TemporaryAddress temporary;
    if (needsAlias(target)) {
        if (!elevated_)
            throw Failure{L"请打开跨网段窗口后再搜索 / Open the cross-subnet window to search"};
        binding = temporary.acquire(target.adapter, target.subnet, 0, stop);
    }
    std::atomic<Ip> next{target.subnet.first()};
    std::atomic<unsigned> count{};
    const auto last = target.subnet.last();
    std::vector<std::jthread> probes;
    for (unsigned i = 0; i < 16; ++i) {
        probes.emplace_back([&, stop] {
            while (!stop.stop_requested()) {
                const auto ip = next.fetch_add(1);
                if (ip > last) return;
                if (ip == binding.source) continue;
                const Endpoint endpoint{ip, target.endpoint.port};
                try {
                    Connection probe;
                    probe.open(endpoint, binding, stop, 650ms);
                    const auto data = probe.info(stop, 750ms);
                    if (data.network.endpoint != endpoint || !probe.echo(stop)) continue;
                    ++count;
                    Event event{};
                    event.kind = EventKind::hit;
                    event.hit = Hit{{endpoint, target.adapter, target.subnet}, data};
                    emit(std::move(event));
                } catch (const Cancelled&) {
                    return;
                } catch (const Failure&) {
                    // A candidate may be offline or speak another protocol.
                }
            }
        });
    }
    probes.clear();
    if (stop.stop_requested()) throw Cancelled{};
    state(Phase::offline, L"搜索完成 · " + std::to_wstring(count.load()) +
                         L" 台设备 / Search complete");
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
    state(Phase::restarting, L"设备正在重启 / Device restarting");
    connection_.restart(stop);
    online_ = false;
    pause(stop, 5s);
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
        } catch (const Failure&) {
            // The device can still be starting up at the new endpoint.
        }
        connection_.close();
        pause(stop, 600ms);
    }
    throw Failure{L"重启后无法验证 " + formatEndpoint(target.endpoint) + L" / Restart verification failed"};
}
void Session::execute(const Job& job, std::stop_token stop) {
    if (job.action == Action::scan) {
        disconnect();
        state(Phase::busy, L"正在搜索 / Searching");
        scan(job.target, stop);
        return;
    }
    if (job.action == Action::connect) {
        disconnect();
        state(Phase::busy, L"正在连接 / Connecting");
        open(job.target, stop);
        auto info = connection_.info(stop);
        active_ = job.target;
        canWrite_ = info.verifiedHardware() || job.allowUnverified;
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
                  pending_ ? restartPending : (canWrite_ ? connected :
                  L"硬件标识待确认，当前只读 / Unverified hardware, read only"));
        }
        return;
    }
    if (!online_ || !last_) throw Failure{L"请先连接设备 / Connect to the device first"};
    lease_.renew();
    if (job.action == Action::refresh) {
        snapshot(connection_.info(stop));
        return;
    }
    if (!canWrite_)
        throw Failure{L"请确认设备硬件标识 / Confirm the device hardware first"};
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
    previous_ = current.network;
    pendingBoard_ = current;
    pending_ = desired;
    pendingEvent();
    connection_.send(networkCommand(desired), stop);
    pause(stop, 800ms);
    state(Phase::restartPending, restartPending);
}
}
