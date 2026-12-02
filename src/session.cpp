#include "session.hpp"
#include "native.hpp"
#include <utility>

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

Session::Session(bool elevated, std::function<void()> notify, NetworkService* service, OpenDevice openDevice)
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
        target.expectedMac = info.network.mac;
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
    event.adapterKey = sessionAdapter_.key;
    event.pending = pending_;
    emit(std::move(event));
}
void Session::closeLink() {
    connection_.close();
    if (const auto slot = std::exchange(pin_, 0u)) {
        try { service_->releasePin(slot); }
        catch (...) { lease_.release(); throw; }
    }
    lease_.release();
}
std::wstring Session::disconnect() {
    std::wstring error;
    try { closeLink(); } catch (const Failure& failure) { error = failure.message; }
    online_ = false;
    { std::scoped_lock lock(endpointMutex_); reserved_.clear(); verifiedHit_.reset(); }
    last_.reset();
    return error;
}
void Session::fail(const std::wstring& message) {
    auto cleanup = disconnect();
    state(Phase::offline, cleanup.empty() ? message : std::move(cleanup));
}
void Session::renewPin(bool force) {
    if (pin_ && (force || Clock::now() >= nextPinRenewal_)) {
        service_->renewPin(pin_);
        nextPinRenewal_ = Clock::now() + 3s;
    }
}
Info Session::readTarget(const Target& target, std::stop_token stop) {
    renewPin();
    auto info = connection_.info(stop);
    if (previous_ && pending_ && pendingBoard_ && target.endpoint == previous_->endpoint &&
        info.network == *pending_ && info.boot == pendingBoard_->boot &&
        matchesBoard(*pendingBoard_, info, pending_->mac)) {
        const bool expectedOriginal = target.expectedMac && *target.expectedMac == previous_->mac;
        const bool sameSocket = online_ && active_.endpoint == target.endpoint &&
                                active_.expectedMac == target.expectedMac;
        // Firmware can report the staged values while its TCP endpoint is still the old one.
        // For a staged MAC change, also require a previously verified or pinned connection.
        if ((!target.expectedMac || expectedOriginal) &&
            (info.network.mac == previous_->mac || (expectedOriginal && ((target.directed && pin_) || sameSocket))))
            info.network = *previous_;
    }
    if (target.expectedMac && (info.network.mac != *target.expectedMac || info.network.endpoint != target.endpoint))
        throw Failure{L"连接读回的 MAC 或地址与所选设备不符 / Readback MAC or endpoint does not match the selected device"};
    return info;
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
                auto cleanup = disconnect();
                state(Phase::offline, cleanup.empty() ? L"已断开或取消 / Disconnected or cancelled" : cleanup);
                continue;
            }
            job.swap(job_);
            operation = cancel_.get_token();
        }
        try {
            if (job) execute(*job, operation);
            else if (online_) {
                lease_.renew();
                snapshot(readTarget(active_, operation));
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
    closeLink();
    reserve({target.adapter.binding.index, target.endpoint.ip}, false, stop);
    binding_ = target.adapter.binding;
    if (needsAlias(target)) {
        if (!elevated_)
            throw Failure{L"此网段需要管理员权限或有效路由 / This subnet requires administrator access or a route"};
        binding_ = lease_.acquire(target.adapter, target.subnet, target.endpoint.ip, stop);
    }
    if (binding_.index ? NeighborPin::recoveryPending(binding_.index, target.endpoint.ip) :
        std::ranges::any_of(adapters(), [&](const auto& adapter) {
            return NeighborPin::recoveryPending(adapter.binding.index, target.endpoint.ip);
        }))
        throw Failure{L"目标存在待恢复的邻居映射，请重新启动并授权 / Target neighbor recovery pending; restart and authorize the helper"};
    if (target.directed && target.expectedMac) {
        if (!service_) throw Failure{L"按 MAC 连接需要管理员权限 / Connecting by MAC requires administrator access"};
        pin_ = service_->pin(binding_, target.endpoint, *target.expectedMac);
        nextPinRenewal_ = Clock::now() + 3s;
    }
    if (openDevice_) openDevice_(connection_, target.endpoint, binding_, stop);
    else connection_.open(target.endpoint, binding_, stop);
    sessionAdapter_ = target.adapter;
    if (!binding_.index) {
        const Ip source = connection_.localIp();
        for (const auto& a : adapters()) {
            if (a.binding.source == source) {
                sessionAdapter_ = a;
                std::scoped_lock lock(endpointMutex_);
                reserved_.erase({0, target.endpoint.ip});
                reserved_.insert({a.binding.index, target.endpoint.ip});
                break;
            }
        }
    }
}
std::vector<Subnet> recommendedSubnets(Ip local) {
    std::vector<Subnet> ranges{{0xc0a80000, 24}, {0xc0a80100, 24}};
    if (ranges[1].contains(local)) std::swap(ranges[0], ranges[1]);
    return ranges;
}

bool Session::containsAddress(const std::set<ProbeAddress>& entries, ProbeAddress address) {
    return entries.contains(address) || entries.contains({0, address.ip}) ||
           (!address.index && std::ranges::any_of(entries, [address](const auto& entry) {
               return address.sharesLink(entry);
           }));
}
void Session::reserve(ProbeAddress address, bool additional, std::stop_token stop) {
    std::unique_lock lock(endpointMutex_);
    if (!additional) reserved_.clear();
    reserved_.insert(address);
    if (nativeProbe_ && address.sharesLink(nativeProbe_->first)) nativeProbe_->second.request_stop();
    if (!endpointFree_.wait(lock, stop, [&] { return !containsAddress(probing_, address); }))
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
        std::set<std::pair<Endpoint, Mac>> reported;
        auto publish = [&](Hit hit) {
            hit.target.expectedMac = hit.info.network.mac;
            const bool added = reported.insert({hit.target.endpoint, hit.info.network.mac}).second;
            if (!added && !hit.target.directed) return;
            Event event{};
            event.kind = EventKind::hit;
            event.hit = std::move(hit);
            emit(std::move(event));
            if (added) ++progress.found;
        };
        auto report = [&] {
            std::optional<Hit> live;
            {
                std::scoped_lock lock(endpointMutex_);
                if (verifiedHit_ && verifiedHit_->target.endpoint.port == port &&
                    verifiedHit_->target.adapter.key == adapter.key &&
                    verifiedHit_->target.adapter.binding.index == adapter.binding.index &&
                    !reported.contains({verifiedHit_->target.endpoint, verifiedHit_->info.network.mac})) live = verifiedHit_;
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
                        const ProbeAddress candidate{adapter.binding.index, ip};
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
                                        if (!containsAddress(reserved_, candidate)) {
                                            probing_.insert(candidate);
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
                            probing_.erase(candidate);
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

        const auto nativeRange = std::ranges::find_if(ranges, [](const Subnet& range) {
            return factoryIp >= range.first() && factoryIp <= range.last();
        });
        if (nativeRange != ranges.end() && !stop.stop_requested()) {
            auto setNativeNote = [&](std::wstring text) {
                std::scoped_lock lock(reportMutex);
                progress.nativeNote = std::move(text);
                report();
            };
            auto fallback = [&](const std::wstring& reason) {
                setNativeNote(L"原生发现不可用，已使用 TCP 搜索：" + side(reason, false) +
                              L" / Native discovery unavailable; used TCP search: " + side(reason, true));
            };
            if (!service_) {
                fallback(L"缺少管理员权限 / Administrator access unavailable");
            } else {
                std::stop_source operation;
                const ProbeAddress candidate{adapter.binding.index, factoryIp};
                bool claimed{};
                {
                    std::scoped_lock lock(endpointMutex_);
                    if (!containsAddress(reserved_, candidate)) {
                        probing_.insert(candidate);
                        nativeProbe_ = {candidate, operation};
                        claimed = true;
                    }
                }
                if (claimed) {
                    std::stop_callback cancelled(stop, [&] { operation.request_stop(); });
                    const auto token = operation.get_token();
                    const auto deadline = Clock::now() + 30s;
                    std::jthread timer([&](std::stop_token done) {
                        std::mutex mutex;
                        std::condition_variable_any signal;
                        std::unique_lock lock(mutex);
                        signal.wait_until(lock, done, deadline, [] { return false; });
                        if (!done.stop_requested()) operation.request_stop();
                    });
                    unsigned unverified{};
                    try {
                        setNativeNote(L"正在核验同 IP 设备 / Verifying devices that share an IP");
                        TemporaryAddress address(service_);
                        const Target target{{factoryIp, port}, adapter, *nativeRange, {}, true};
                        auto binding = adapter.binding;
                        if (needsAlias(target)) binding = address.acquire(adapter, *nativeRange, factoryIp, token);
                        auto macs = service_->collect(binding, factoryIp, token);
                        if (!macs.size && std::ranges::any_of(reported, [port](const auto& row) {
                                return row.first == Endpoint{factoryIp, port};
                            })) {
                            // Retry once when TCP already proved the board was reachable.
                            macs = service_->collect(binding, factoryIp, token);
                            if (!macs.size) throw Failure{L"未收到目标 ARP 应答 / No target ARP replies captured"};
                        }
                        unverified = macs.size + macs.unverified;
                        for (unsigned i = 0; i < macs.size; ++i) {
                            pause(token, 0ms);
                            const auto mac = macs.values[i];
                            std::optional<Info> found;
                            // Close the TCP connection before dropping its neighbor mapping.
                            {
                                const auto cutoff = std::min(deadline, Clock::now() + 3s);
                                const auto slot = service_->pin(binding, target.endpoint, mac);
                                try {
                                    Connection probe;
                                    pause(token, std::chrono::ceil<std::chrono::milliseconds>(nextStart - Clock::now()));
                                    auto budget = [&] { return std::chrono::ceil<std::chrono::milliseconds>(cutoff - Clock::now()); };
                                    if (openDevice_) openDevice_(probe, target.endpoint, binding, token);
                                    else {
                                        const bool opened = probe.startOpen(target.endpoint, binding, token);
                                        if (!opened) probe.finishOpen(token, std::min(900ms, budget()));
                                    }
                                    nextStart = Clock::now() + std::chrono::milliseconds(settings.intervalMs);
                                    auto info = probe.info(token, std::min(850ms, budget()));
                                    if (info.network.endpoint == target.endpoint && info.network.mac == mac &&
                                        probe.echo(token, std::min(800ms, budget())))
                                        found = info;
                                } catch (const Failure&) {
                                    // An ARP responder without a matching protocol reply is not a board.
                                } catch (...) {
                                    service_->releasePin(slot);
                                    throw;
                                }
                                service_->releasePin(slot);
                            }
                            if (found) {
                                --unverified;
                                auto directed = target;
                                directed.expectedMac = mac;
                                std::scoped_lock lock(reportMutex);
                                publish({std::move(directed), *found});
                                report();
                            }
                        }
                        if (unverified)
                            setNativeNote(L"未核验的 ARP 候选：" + std::to_wstring(unverified) +
                                          L" / Unverified ARP candidates: " + std::to_wstring(unverified));
                        else setNativeNote({});
                    } catch (const Cancelled&) {
                        if (stop.stop_requested()) setNativeNote({});
                        else if (Clock::now() >= deadline)
                            fallback(L"核验超时，剩余候选 " + std::to_wstring(unverified) +
                                     L" / Verification timed out, remaining candidates " + std::to_wstring(unverified));
                        else setNativeNote(L"已让出目标供设备连接 / Target released for device connection");
                    } catch (const Failure& error) {
                        fallback(error.message);
                    } catch (const std::exception&) {
                        fallback(L"原生核验失败 / Native verification failed");
                    }
                    timer.request_stop();
                    {
                        std::scoped_lock lock(endpointMutex_);
                        nativeProbe_.reset();
                        probing_.erase(candidate);
                    }
                    endpointFree_.notify_all();
                } else setNativeNote(L"目标正在连接或配置，已暂缓同 IP 核验 / Same-IP verification deferred while the target is in use");
            }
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
        target.expectedMac = pending_->mac;
        if (pending_->endpoint.ip != active_.endpoint.ip) target.directed = false;
        if (target.adapter.binding.index && !target.subnet.contains(target.endpoint.ip)) {
            const auto prefix = std::clamp(static_cast<unsigned>(std::popcount(pending_->mask)), 24u, 30u);
            target.subnet = {target.endpoint.ip & prefixMask(prefix), prefix};
        }
    }
    reserve({sessionAdapter_.binding.index, target.endpoint.ip}, true, stop);
    { std::scoped_lock lock(endpointMutex_); verifiedHit_.reset(); }
    state(Phase::restarting, L"设备正在重启 / Device restarting");
    renewPin(true);
    connection_.restart(stop);
    closeLink();
    online_ = false;
    pause(stop, 5s);
    std::wstring lastFailure;
    const auto deadline = Clock::now() + 15s;
    while (Clock::now() < deadline) {
        try {
            open(target, stop);
            auto info = readTarget(target, stop);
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
        closeLink();
        pause(stop, 600ms);
    }
    throw Failure{lastFailure.empty() ? L"重启验证超时 / Restart verification timed out" : lastFailure};
}
void Session::execute(const Job& job, std::stop_token stop) {
    if (job.action == Action::connect) {
        if (auto cleanup = disconnect(); !cleanup.empty()) throw Failure{cleanup};
        state(Phase::connecting, L"正在连接 / Connecting");
        // The board accepts one effective client. Give its previous probe or
        // user session time to close before starting another handshake.
        Info info;
        for (unsigned attempt = 0; ; ++attempt) {
            pause(stop, attempt == 0 ? 250ms : 650ms);
            try {
                open(job.target, stop);
                info = readTarget(job.target, stop);
                break;
            } catch (const Failure&) {
                closeLink();
                if (attempt == 2) throw;
            }
        }
        active_ = job.target;
        active_.expectedMac = info.network.mac;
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
    renewPin(job.action != Action::refresh);
    if (job.action == Action::refresh) {
        snapshot(readTarget(active_, stop));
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
    const auto current = readTarget(active_, stop);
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
    reserve({sessionAdapter_.binding.index, desired.endpoint.ip}, true, stop);
    renewPin(true);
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
        const auto before = readTarget(active_, stop);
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
                // The stored MAC is unknown if a directed socket dropped before giving a readback.
                if (active_.directed) throw;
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
            if (current.network.mac != before.network.mac) {
                active_.expectedMac = current.network.mac;
                if (active_.directed) {
                    open(active_, stop);
                    current = readTarget(active_, stop);
                }
            }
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
