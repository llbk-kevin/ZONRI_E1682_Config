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

std::wstring side(const std::wstring& text, bool english) {
    const auto pos = text.find(L" / ");
    if (pos == text.npos) return text;
    return english ? text.substr(pos + 3) : text.substr(0, pos);
}

bool needsAlias(const Target& target) {
    if (!target.adapter.binding.index || !target.subnet.prefix) return false;
    const auto& adapter = target.adapter;
    const auto mask = prefixMask(adapter.prefix);
    return (target.endpoint.ip & mask) != (adapter.binding.source & mask) &&
           !specificRoute(target.endpoint.ip, adapter.binding.index);
}
}

Session::Session(bool elevated, std::function<void()> notify, AddressService* service, OpenDevice openDevice)
    : openDevice_(std::move(openDevice)), service_(service), elevated_(elevated), notify_(std::move(notify)), lease_(service),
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
void Session::snapshot(const Info& info, Fields applied) {
    last_ = info;
    {
        std::scoped_lock lock(endpointMutex_);
        Target target = active_;
        target.adapter = sessionAdapter_;
        const bool unverifiedMove = pending_ && previous_ && pendingBoard_ &&
            previous_->endpoint != pending_->endpoint && target.endpoint == pending_->endpoint &&
            !verified(*pendingBoard_, info);
        if (unverifiedMove) verifiedHit_.reset();
        else verifiedHit_ = Hit{std::move(target), info};
    }
    Event event{};
    event.kind = EventKind::snapshot;
    event.info = info;
    event.applied = applied;
    emit(std::move(event));
}
void Session::pendingEvent(Fields applied) {
    Event event{};
    event.kind = EventKind::networkPending;
    event.applied = applied;
    event.previous = previous_;
    event.pending = pending_;
    emit(std::move(event));
}
void Session::disconnect() {
    connection_.close();
    lease_.release();
    online_ = false;
    { std::scoped_lock lock(endpointMutex_); reserved_.clear(); verifiedHit_.reset(); }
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
            throw Failure{L"此网段需要管理员权限或有效路由 / This subnet requires administrator access or a route"};
        binding_ = lease_.acquire(target.adapter, target.subnet, target.endpoint.ip, stop);
    }
    if (openDevice_) openDevice_(connection_, target.endpoint, binding_, stop);
    else connection_.open(target.endpoint, binding_, stop);
    sessionAdapter_ = target.adapter;
    if (!binding_.index) {
        const Ip source = connection_.localIp();
        for (const auto& a : adapters()) {
            if (a.binding.source == source) { sessionAdapter_ = a; break; }
        }
    }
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

void Session::startScan(Adapter adapter, std::uint16_t port, std::vector<Subnet> ranges, ScanSettings settings) {
    if (!settings.valid()) settings = {};
    // The UI starts another scan only after receiving the preceding final event.
    scanner_ = std::jthread([this, adapter, port, settings, ranges = std::move(ranges)](std::stop_token stop) {
        ScanProgress progress;
        for (auto subnet : ranges) progress.total += subnet.last() - subnet.first() + 1;
        std::mutex reportMutex;
        std::set<Ip> reported;
        auto publish = [&](Hit hit) {
            if (!reported.insert(hit.target.endpoint.ip).second) return;
            Event event{};
            event.kind = EventKind::hit;
            event.hit = std::move(hit);
            emit(std::move(event));
            ++progress.found;
        };
        auto report = [&] {
            std::optional<Hit> live;
            {
                std::scoped_lock lock(endpointMutex_);
                if (verifiedHit_ && verifiedHit_->target.endpoint.port == port &&
                    verifiedHit_->target.adapter.key == adapter.key &&
                    verifiedHit_->target.adapter.binding.index == adapter.binding.index &&
                    !reported.contains(verifiedHit_->target.endpoint.ip)) live = verifiedHit_;
            }
            if (live) {
                const Ip ip = live->target.endpoint.ip;
                for (const auto& range : ranges) {
                    if (ip < range.first() || ip > range.last()) continue;
                    live->target.subnet = range;
                    publish(std::move(*live));
                    break;
                }
            }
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
            TemporaryAddress lease(service_);
            try {
                if (needsAlias({{subnet.first(), port}, adapter, subnet})) {
                    if (!elevated_) throw Failure{L"缺少管理员权限，已跳过 / Skipped: administrator access required"};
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
            for (unsigned i = 0; i < std::min(settings.concurrency, subnet.last() - subnet.first() + 1); ++i) {
                probes.emplace_back([&, stop] {
                    while (!stop.stop_requested()) {
                        const auto ip = next.fetch_add(1);
                        if (ip > subnet.last()) return;
                        bool claimed = false;
                        std::optional<Info> found;
                        try {
                            if (ip != binding.source && ip != adapter.binding.source) {
                                Connection probe;
                                bool connected = false;
                                {
                                    std::unique_lock slot(pacing);
                                    {
                                        std::scoped_lock lock(endpointMutex_);
                                        if (!reserved_.contains(ip)) {
                                            probing_.insert(ip);
                                            claimed = true;
                                        }
                                    }
                                    if (claimed) {
                                        pause(stop, std::chrono::ceil<std::chrono::milliseconds>(nextStart - Clock::now()));
                                        lease.renew();
                                        const auto interval = std::chrono::milliseconds(settings.intervalMs);
                                        // Serialize the actual connect call. Waiting for the handshake stays concurrent.
                                        try { connected = probe.startOpen({ip, port}, binding, stop); }
                                        catch (...) { nextStart = Clock::now() + interval; throw; }
                                        nextStart = Clock::now() + interval;
                                    }
                                }
                                if (claimed) {
                                    if (!connected) probe.finishOpen(stop, 650ms);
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
                        if (found) publish(Hit{{{ip, port}, adapter, subnet}, *found});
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

Network restoredNetwork(Network net, Fields fields) {
    if (has(fields, Field::ip)) net.endpoint.ip = 0xc0a801fa;
    if (has(fields, Field::port)) net.endpoint.port = 6000;
    if (has(fields, Field::gateway)) net.gateway = 0xc0a80101;
    if (has(fields, Field::mask)) net.mask = 0xffffff00;
    return net;
}

bool Session::verified(const Info& before, const Info& after) const {
    const auto& target = pending_ ? *pending_ : before.network;
    return matchesBoard(before, after, target.mac) && after.boot != before.boot &&
           after.network == target && (!has(pendingAdc_, Field::range) || after.range == 2) &&
           (!has(pendingAdc_, Field::rate) || after.divider == 650);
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
    { std::scoped_lock lock(endpointMutex_); verifiedHit_.reset(); }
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
            if (verified(before, info)) {
                online_ = true;
                active_ = target;
                pending_.reset();
                previous_.reset();
                pendingBoard_.reset();
                pendingAdc_ = 0;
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
        state(Phase::connecting, L"正在连接 / Connecting");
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
            verified(*pendingBoard_, info)) {
            pending_.reset();
            previous_.reset();
            pendingBoard_.reset();
            pendingAdc_ = 0;
            pendingEvent();
            state(Phase::ready, L"新地址读回已验证 / New endpoint verified");
        } else if (pending_ && pendingBoard_ &&
                   !matchesBoard(*pendingBoard_, info, pendingBoard_->network.mac) &&
                   !matchesBoard(*pendingBoard_, info, pending_->mac)) {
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
        if (pendingBoard_ && !matchesBoard(*pendingBoard_, *last_, pendingBoard_->network.mac) &&
            !matchesBoard(*pendingBoard_, *last_, pending_->mac)) {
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
    if (job.action == Action::restore) {
        restore(job.fields, stop);
        return;
    }
    const auto current = connection_.info(stop);
    auto desired = job.network;
    if (!has(job.fields, Field::mac)) desired.mac = current.network.mac;
    if (!validNetwork(desired)) {
        state(Phase::ready, L"网络参数无效 / Invalid network settings");
        return;
    }
    if (desired == current.network) {
        state(Phase::ready, L"网络参数已是当前值 / Network settings already match");
        return;
    }
    try { checkDestination(current, desired, stop); }
    catch (const Failure& error) { state(Phase::ready, error.message); return; }
    stageNetwork(current, desired, networkFields, stop);
    state(Phase::restartPending, restartPending);
}
void Session::checkDestination(const Info& before, const Network& desired, std::stop_token stop) {
    if (before.network.endpoint.ip == desired.endpoint.ip) return;
    Target target = active_;
    target.endpoint = desired.endpoint;
    const unsigned prefix = std::clamp(static_cast<unsigned>(std::popcount(desired.mask)), 24u, 30u);
    target.subnet = {target.endpoint.ip & prefixMask(prefix), prefix};
    TemporaryAddress probe(service_);
    Binding source = binding_;
    if (elevated_ && needsAlias(target) && !target.subnet.contains(source.source))
        source = probe.acquire(target.adapter, target.subnet, target.endpoint.ip, stop);
    if (occupiedOnLink(target.endpoint.ip, source, before.network.mac))
        throw Failure{L"目标 IP 已被使用 / Target IP is already in use"};
}
void Session::stageNetwork(const Info& before, const Network& desired, Fields applied, std::stop_token stop) {
    reserve(desired.endpoint, true, stop);
    connection_.send(networkCommand(desired), stop);
    if (!previous_) previous_ = before.network;
    pendingBoard_ = before;
    pending_ = desired;
    pendingEvent(applied);
    pause(stop, 800ms);
}

void Session::restore(Fields fields, std::stop_token stop) {
    if (!fields || (fields & ~127u)) { state(Phase::ready, connected); return; }
    std::wstring doneZh, doneEn, step = L"回读当前配置 / Read current settings";
    auto completed = [&](const wchar_t* zh, const wchar_t* en) {
        if (!doneZh.empty()) { doneZh += L"、"; doneEn += L", "; }
        doneZh += zh;
        doneEn += en;
    };
    try {
        const auto before = connection_.info(stop);
        auto current = before;
        if (fields & networkFields) {
            const auto desired = restoredNetwork(before.network, fields);
            step = L"检查网络设置 / Validate network settings";
            if (!validNetwork(desired, true))
                throw Failure{L"网络参数无效 / Invalid network settings"};
            try { checkDestination(before, desired, stop); }
            catch (const Failure& error) { state(Phase::ready, error.message); return; }
        }
        if (has(fields, Field::range)) {
            step = L"恢复输入量程 / Restore input range";
            current = connection_.applyAdc(true, 2, stop);
            snapshot(current, flag(Field::range));
            completed(L"量程", L"range");
        }
        if (has(fields, Field::rate)) {
            step = L"恢复采样率 / Restore sample rate";
            current = connection_.applyAdc(false, 650, stop);
            snapshot(current, flag(Field::rate));
            completed(L"采样率", L"sample rate");
        }
        if (has(fields, Field::mac)) {
            step = L"恢复设备预存 MAC / Restore stored MAC";
            connection_.send(command(0xa3a1, Bytes{0x12, 0x34, 0x01, 0x1f}), stop);
            pause(stop, 800ms);
            try {
                current = connection_.info(stop);
            } catch (const Failure&) {
                // Some cards drop the old TCP session when their active MAC changes.
                pause(stop, 500ms);
                open(active_, stop);
                current = connection_.info(stop);
            }
            auto expected = before.network;
            expected.mac = current.network.mac;
            if (!matchesBoard(before, current, expected.mac) || !parseMac(formatHex(expected.mac)) ||
                current.network != expected || current.boot != before.boot)
                throw Failure{L"恢复 MAC 后回读不符 / Invalid readback after restoring MAC"};
            previous_ = before.network;
            pendingBoard_ = current;
            pending_ = current.network;
            pendingAdc_ = fields & ~networkFields;
            pendingEvent(flag(Field::mac));
            snapshot(current, flag(Field::mac));
            completed(L"MAC", L"MAC");
        }
        // ADC readbacks can refresh other fields. Build the wire frame from the latest device values.
        const auto desired = restoredNetwork(current.network, fields);
        if (desired != current.network) {
            step = L"写入网络参数 / Write network settings";
            stageNetwork(current, desired, fields & networkFields, stop);
        }
        if (pending_) {
            pendingAdc_ = fields & ~networkFields;
            snapshot(current, fields);
            const bool offLink = desired.gateway && ((desired.gateway ^ desired.endpoint.ip) & desired.mask);
            state(Phase::restartPending, offLink ?
                L"等待重启，网关与 IP 不同网段 / Restart required; gateway is outside the IP subnet" : restartPending);
        } else {
            snapshot(current, fields);
            state(Phase::ready, L"所选设置已恢复 / Selected settings restored");
        }
    } catch (const Failure& error) {
        if (doneZh.empty()) { doneZh = L"无"; doneEn = L"none"; }
        throw Failure{L"已完成 " + doneZh + L"；" + side(step, false) + L"失败：" + side(error.message, false) +
                      L" / Completed " + doneEn + L"; " + side(step, true) + L" failed: " + side(error.message, true)};
    }
}
}
