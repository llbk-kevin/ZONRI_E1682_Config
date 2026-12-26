#include "session.hpp"
#include "native.hpp"
#include <utility>

#include <algorithm>
#include <atomic>
#include <bit>

namespace e1682 {
namespace {
constexpr auto connected = L"已连接 / Connected";
constexpr auto identityMismatch = L"连接读回的 MAC 或地址与所选设备不符 / Readback MAC or endpoint does not match the selected device";
constexpr auto macRequiresUnique = L"恢复 MAC 需要先给所选板卡分配独立 IP；尚未写入设备 / Move the selected board to a unique IP before restoring its MAC; no device writes were made";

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
    bool notify;
    {
        std::scoped_lock lock(mutex_);
        notify = events_.empty();
        events_.push_back(std::move(event));
    }
    if (notify) notify_();
}
void Session::state(Phase phase, std::wstring text) {
    Event event{};
    event.kind = EventKind::state;
    event.phase = phase;
    event.text = std::move(text);
    if (online_) event.path = active_.directed ? LinkPath::directed : LinkPath::tcp;
    emit(std::move(event));
}
void Session::snapshot(const Info& info, Fields applied) {
    last_ = info;
    Target target = active_;
    target.adapter = sessionAdapter_;
    target.expectedMac = info.network.mac;
    {
        std::scoped_lock lock(endpointMutex_);
        const bool unverifiedMove = pending_ && previous_ && pendingBoard_ &&
            previous_->endpoint != pending_->endpoint && target.endpoint == pending_->endpoint &&
            !verified(*pendingBoard_, info);
        if (unverifiedMove) verifiedHit_.reset();
        else verifiedHit_ = Hit{target, info};
    }
    Event event{};
    event.kind = EventKind::snapshot;
    event.info = info;
    event.target = std::move(target);
    event.applied = applied;
    emit(std::move(event));
}
void Session::pendingEvent(Fields applied, bool verified) {
    Event event{};
    event.kind = EventKind::networkPending;
    event.applied = applied;
    event.previous = previous_;
    event.adapterKey = sessionAdapter_.key;
    event.pending = pending_;
    event.directed = pendingTarget_ && pendingTarget_->directed;
    event.uncertain = networkUncertain_;
    event.verified = verified;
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
    auto detail = message;
    if (pendingTarget_) {
        const auto target = formatEndpoint(pendingTarget_->endpoint) + L" · MAC " + formatHex(*pendingTarget_->expectedMac);
        detail = side(message, false) + L"；待核验 " + target + L" / " + side(message, true) + L"; pending verification " + target;
    } else if (unverifiedMac_) {
        const auto source = formatEndpoint(unverifiedMac_->network.endpoint) + L" · MAC " + formatHex(unverifiedMac_->network.mac);
        detail = side(message, false) + L"；原端点 " + source + L" / " + side(message, true) + L"; original endpoint " + source;
    }
    if (!cleanup.empty()) detail = side(detail, false) + L"；" + side(cleanup, false) +
                                      L" / " + side(detail, true) + L"; " + side(cleanup, true);
    state(Phase::offline, std::move(detail));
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
    if (pending_ && pendingBoard_ && target.endpoint == pendingBoard_->network.endpoint &&
        info.network == *pending_ && info.boot == pendingBoard_->boot &&
        matchesBoard(*pendingBoard_, info, pending_->mac)) {
        const auto& original = pendingBoard_->network;
        // A staged IP/MAC can appear in A452 before the old TCP endpoint changes.
        if ((!target.expectedMac || *target.expectedMac == original.mac) &&
            (info.network.mac == original.mac || (target.directed && pin_) || target.endpoint.ip != factoryIp))
            info.network = original;
    }
    // Manual connections do not know the MAC until the first verified reply.
    if (info.network.endpoint != target.endpoint ||
        (target.expectedMac && info.network.mac != *target.expectedMac))
        throw Failure{identityMismatch};
    return info;
}

void Session::run(std::stop_token stop) {
    bool cancellationReported = false;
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
                if (!std::exchange(cancellationReported, false))
                    fail(L"已断开或取消 / Disconnected or cancelled");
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
            cancellationReported = operation.stop_requested();
            fail(L"已取消；发送结果或重启状态待核验 / Cancelled; sent settings or restart may need verification");
        } catch (const Failure& error) {
            cancellationReported = operation.stop_requested();
            fail(error.message);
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
                                        try {
                                            if (!openDevice_) connected = probe.startOpen({ip, port}, binding, stop);
                                        }
                                        catch (...) { nextStart = Clock::now() + interval; throw; }
                                        nextStart = Clock::now() + interval;
                                    }
                                }
                                if (claimed) {
                                    // Injected transports complete the whole handshake outside the pacing lock.
                                    if (openDevice_) openDevice_(probe, {ip, port}, binding, stop);
                                    else if (!connected) probe.finishOpen(stop, 650ms);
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
    if (has(fields, Field::ip)) net.endpoint.ip = factoryIp;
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

void Session::clearPending(bool verified) {
    pending_.reset();
    previous_.reset();
    pendingBoard_.reset();
    pendingAdc_ = 0;
    networkUncertain_ = restartRequested_ = false;
    pendingEvent(0, verified);
    pendingTarget_.reset();
}

std::wstring Session::pendingStatus(bool offLink) const {
    std::wstring zh = networkUncertain_ ? L"网络写入结果待确认" : L"已发送网络设置，等待重启";
    std::wstring en = networkUncertain_ ? L"Network write result is uncertain" : L"Network settings sent, restart required";
    if (pendingTarget_ && pendingTarget_->endpoint.ip == factoryIp) {
        zh += L"；出厂 IP 可共享，重启后按 MAC 连接本设备";
        en += L"; factory IP can be shared, reconnect by MAC after restart";
    }
    if (offLink) {
        zh += L"；网关与 IP 不同网段";
        en += L"; gateway is outside the IP subnet";
    }
    return zh + L" / " + en;
}

Target Session::retryTarget(Target requested) const {
    if (!pendingTarget_ || !pendingBoard_) return requested;
    const auto& source = pendingBoard_->network;
    const bool oldEndpoint = requested.endpoint == source.endpoint &&
        (!requested.expectedMac || *requested.expectedMac == source.mac ||
         (previous_ && *requested.expectedMac == previous_->mac));
    const bool newEndpoint = requested.endpoint == pendingTarget_->endpoint &&
        (!requested.expectedMac || requested.expectedMac == pendingTarget_->expectedMac);
    if (newEndpoint && (restartRequested_ || !oldEndpoint)) return *pendingTarget_;
    if (oldEndpoint) {
        auto original = active_;
        original.endpoint = source.endpoint;
        original.expectedMac = source.mac;
        original.directed = original.directed || source.endpoint.ip == factoryIp;
        return original;
    }
    throw Failure{L"请先核验原板卡的待处理设置 / Verify the original board's pending settings first"};
}

void Session::finishRestart(std::stop_token stop) {
    const auto before = pendingBoard_ ? *pendingBoard_ : *last_;
    const auto target = pendingTarget_.value_or(active_);
    if (pending_ && target.directed) {
        try { checkDestination(before, *pending_, stop); }
        catch (const Failure& error) {
            state(Phase::restartPending,
                  L"重启前定向连接复核失败：" + side(error.message, false) +
                  L" / MAC reconnect preflight failed before restart: " + side(error.message, true));
            return;
        }
    }
    reserve({sessionAdapter_.binding.index, target.endpoint.ip}, true, stop);
    { std::scoped_lock lock(endpointMutex_); verifiedHit_.reset(); }
    state(Phase::restarting, L"设备正在重启 / Device restarting");
    renewPin(true);
    if (pending_) restartRequested_ = true;
    try { connection_.restart(stop); }
    catch (const Failure&) {
        throw Failure{L"重启命令结果待核验 / Restart command result is uncertain"};
    }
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
                clearPending(true);
                snapshot(info);
                state(Phase::ready, L"重启后读回已验证 / Readback verified after restart");
                return;
            }
            lastFailure = L"重连后身份或配置不符 / Identity or settings mismatch";
        } catch (const Failure& error) {
            if (error.message == identityMismatch) throw;
            lastFailure = error.message;
        }
        closeLink();
        pause(stop, 600ms);
    }
    throw Failure{lastFailure.empty() ? L"重启验证超时 / Restart verification timed out" : lastFailure};
}
void Session::execute(const Job& job, std::stop_token stop) {
    if (job.action == Action::connect) {
        if (online_ && pending_) {
            state(Phase::restartPending, pendingStatus());
            snapshot(*last_);
            return;
        }
        if (auto cleanup = disconnect(); !cleanup.empty()) throw Failure{cleanup};
        state(Phase::connecting, L"正在连接 / Connecting");
        // The board accepts one effective client. Give its previous probe or
        // user session time to close before starting another handshake.
        auto target = retryTarget(job.target);
        if (unverifiedMac_ && job.target.endpoint != unverifiedMac_->network.endpoint)
            throw Failure{L"请先在原独立 IP 核验 MAC 恢复结果 / Verify the MAC recovery at its original unique IP first"};
        if (unverifiedMac_) {
            target = active_;
            target.expectedMac.reset();
        }
        Info info;
        for (unsigned attempt = 0; ; ++attempt) {
            pause(stop, attempt == 0 ? 250ms : 650ms);
            try {
                open(target, stop);
                info = unverifiedMac_ ? readRestoredMac(*unverifiedMac_, stop, false) : readTarget(target, stop);
                break;
            } catch (const Failure& error) {
                closeLink();
                if (attempt == 2 || error.message == identityMismatch) throw;
            }
        }
        const bool atPendingTarget = pending_ && pendingBoard_ && target.endpoint == pending_->endpoint;
        const bool verifiedPending = atPendingTarget && verified(*pendingBoard_, info);
        const bool originalAfterRestart = pendingBoard_ && restartRequested_ && !verifiedPending &&
            target.endpoint == pendingBoard_->network.endpoint && info.boot != pendingBoard_->boot &&
            info.network == pendingBoard_->network && matchesBoard(*pendingBoard_, info, info.network.mac);
        if (pendingBoard_ && !verifiedPending && !originalAfterRestart &&
            (target.endpoint != pendingBoard_->network.endpoint || info.boot != pendingBoard_->boot ||
             !matchesBoard(*pendingBoard_, info, pendingBoard_->network.mac)))
            throw Failure{L"待生效配置与原板卡尚未核验 / Pending settings have not been verified against the original board"};
        active_ = target;
        active_.expectedMac = info.network.mac;
        online_ = true;
        if (unverifiedMac_) {
            const auto before = *unverifiedMac_;
            confirmMac(before, info);
        }
        if (verifiedPending || originalAfterRestart) clearPending(verifiedPending);
        snapshot(info);
        state(pending_ ? Phase::restartPending : Phase::ready,
              verifiedPending ? L"新地址读回已验证 / New endpoint verified" :
              originalAfterRestart ? L"已核验原配置，暂存网络设置未生效 / Original configuration verified; staged network settings did not take effect" :
              pending_ ? pendingStatus() : connected);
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
        state(Phase::restartPending, pendingStatus());
        return;
    }
    state(Phase::busy, L"正在应用设置 / Applying settings");
    if (job.action == Action::range || job.action == Action::rate) {
        snapshot(connection_.applyAdc(job.action == Action::range, job.value, last_->network, stop));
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
    Target target;
    try { target = checkDestination(current, desired, stop); }
    catch (const Failure& error) { state(Phase::ready, error.message); return; }
    stageNetwork(current, desired, std::move(target), networkFields, stop);
    state(Phase::restartPending, pendingStatus());
}

Target Session::networkTarget(const Network& desired) const {
    auto target = active_;
    target.adapter = sessionAdapter_;
    target.endpoint = desired.endpoint;
    target.expectedMac = desired.mac;
    target.directed = desired.endpoint.ip == factoryIp ||
                      (active_.directed && desired.endpoint.ip == active_.endpoint.ip);
    const auto prefix = std::clamp(static_cast<unsigned>(std::popcount(desired.mask)), 24u, 30u);
    target.subnet = {target.endpoint.ip & prefixMask(prefix), prefix};
    return target;
}

Target Session::checkDestination(const Info& before, const Network& desired, std::stop_token stop) {
    auto target = networkTarget(desired);
    const bool changedIp = before.network.endpoint.ip != target.endpoint.ip;
    if (!target.directed && !changedIp) return target;
    if (target.directed && (!elevated_ || !service_))
        throw Failure{L"共享出厂 IP 需要管理员网络助手按 MAC 重连；尚未写入设备 / The shared factory IP requires the privileged network helper for MAC reconnect; no device writes were made"};
    const ProbeAddress address{target.adapter.binding.index, target.endpoint.ip};
    bool releaseProbe{};
    if (changedIp) {
        std::scoped_lock lock(endpointMutex_);
        releaseProbe = !reserved_.contains(address);
    }
    const auto clearProbe = [&] {
        if (!releaseProbe) return;
        std::scoped_lock lock(endpointMutex_);
        reserved_.erase(address);
    };
    try {
        if (changedIp) reserve(address, true, stop);
        TemporaryAddress probe(service_);
        Binding source = target.adapter.binding.index ? target.adapter.binding : binding_;
        if (target.subnet.contains(binding_.source)) source = binding_;
        if (elevated_ && needsAlias(target) && !target.subnet.contains(source.source))
            source = probe.acquire(target.adapter, target.subnet, target.endpoint.ip, stop);
        if (target.directed) {
            service_->checkPin(source, target.endpoint, desired.mac, changedIp ? 0 : pin_);
        } else if (occupiedOnLink(target.endpoint.ip, source, before.network.mac)) {
            throw Failure{L"目标 IP 已被使用 / Target IP is already in use"};
        }
    } catch (...) {
        clearProbe();
        throw;
    }
    clearProbe();
    return target;
}

void Session::stageNetwork(const Info& before, const Network& desired, Target target, Fields applied, std::stop_token stop) {
    reserve({sessionAdapter_.binding.index, desired.endpoint.ip}, true, stop);
    renewPin(true);
    if (stop.stop_requested()) throw Cancelled{};
    if (!previous_) previous_ = before.network;
    pendingBoard_ = before;
    pending_ = desired;
    pendingTarget_ = std::move(target);
    networkUncertain_ = true;
    restartRequested_ = false;
    pendingEvent();
    try { connection_.send(networkCommand(desired), stop); }
    catch (const Failure& error) {
        throw Failure{L"网络写入结果待确认：" + side(error.message, false) +
                      L" / Network write result is uncertain: " + side(error.message, true)};
    }
    networkUncertain_ = false;
    pendingEvent(applied);
    pause(stop, 800ms);
}

Info Session::readRestoredMac(const Info& before, std::stop_token stop, bool reconnect) {
    auto read = [&] {
        auto current = connection_.info(stop);
        auto expected = before.network;
        expected.mac = current.network.mac;
        if (!matchesBoard(before, current, expected.mac) || !parseMac(formatHex(expected.mac)) ||
            current.network != expected || current.boot != before.boot ||
            current.range != before.range || current.divider != before.divider)
            throw Failure{identityMismatch};
        return current;
    };
    try {
        const auto current = read();
        if (!reconnect && !connection_.echo(stop))
            throw Failure{L"恢复 MAC 后协议回显不符 / Protocol echo mismatch after restoring MAC"};
        return current;
    } catch (const Failure& error) {
        if (!reconnect || error.message == identityMismatch) throw;
        // A MAC change can close TCP. Only the independent source IP may be reopened unpinned.
        pause(stop, 500ms);
        auto source = active_;
        source.expectedMac.reset();
        open(source, stop);
        const auto current = read();
        if (!connection_.echo(stop))
            throw Failure{L"恢复 MAC 后协议回显不符 / Protocol echo mismatch after restoring MAC"};
        return current;
    }
}

void Session::confirmMac(const Info& before, const Info& current) {
    unverifiedMac_.reset();
    active_.expectedMac = current.network.mac;
    previous_ = before.network;
    pendingBoard_ = current;
    pending_ = current.network;
    pendingTarget_ = networkTarget(current.network);
    pendingEvent(flag(Field::mac));
}
void Session::restore(Fields fields, std::stop_token stop) {
    if (!fields || (fields & ~127u)) { state(Phase::ready, connected); return; }
    std::wstring doneZh, doneEn, step = L"回读当前配置 / Read current settings";
    bool mayHaveWritten = false;
    Fields completedAdc{};
    auto completed = [&](const wchar_t* zh, const wchar_t* en) {
        if (!doneZh.empty()) { doneZh += L"、"; doneEn += L", "; }
        doneZh += zh;
        doneEn += en;
        mayHaveWritten = false;
    };
    const auto details = [&](const std::wstring& reason) {
        const auto zh = doneZh.empty() ? L"无" : doneZh;
        const auto en = doneEn.empty() ? L"none" : doneEn;
        return L"已完成 " + zh + L"；" + side(step, false) + L"失败：" + side(reason, false) +
               (mayHaveWritten ? L"；本步骤结果待确认，后续步骤未执行" : L"；后续步骤未执行") +
               L" / Completed " + en + L"; " + side(step, true) + L" failed: " + side(reason, true) +
               (mayHaveWritten ? L"; this step is unverified, later steps were not run" : L"; later steps were not run");
    };
    try {
        const auto before = readTarget(active_, stop);
        auto current = before;
        if (has(fields, Field::mac) && (active_.endpoint.ip == factoryIp || active_.directed)) {
            state(Phase::ready, macRequiresUnique);
            return;
        }
        auto planned = restoredNetwork(before.network, fields);
        std::optional<Target> preflight;
        if (planned != before.network) {
            step = L"检查网络设置 / Validate network settings";
            if (!validNetwork(planned, true))
                throw Failure{L"网络参数无效 / Invalid network settings"};
            try { preflight = checkDestination(before, planned, stop); }
            catch (const Failure& error) { state(Phase::ready, details(error.message)); return; }
        }
        const auto adc = [&](Field field, bool range, std::uint16_t value) {
            mayHaveWritten = true;
            auto readback = connection_.applyAdc(range, value, current.network, stop);
            if (!matchesBoard(before, readback, current.network.mac) || readback.boot != before.boot ||
                readback.network.endpoint != active_.endpoint)
                throw Failure{identityMismatch};
            current = readback;
            completedAdc |= flag(field);
            snapshot(current, flag(field));
        };
        if (has(fields, Field::range)) {
            step = L"恢复输入量程 / Restore input range";
            adc(Field::range, true, 2);
            completed(L"量程", L"range");
        }
        if (has(fields, Field::rate)) {
            step = L"恢复采样率 / Restore sample rate";
            adc(Field::rate, false, 650);
            completed(L"采样率", L"sample rate");
        }
        if (has(fields, Field::mac)) {
            step = L"恢复设备预存 MAC / Restore stored MAC";
            if (stop.stop_requested()) throw Cancelled{};
            const auto beforeMac = current;
            unverifiedMac_ = beforeMac;
            pendingAdc_ = completedAdc;
            mayHaveWritten = true;
            connection_.send(command(0xa3a1, Bytes{0x12, 0x34, 0x01, 0x1f}), stop);
            pause(stop, 800ms);
            current = readRestoredMac(beforeMac, stop, true);
            confirmMac(beforeMac, current);
            pendingAdc_ = completedAdc;
            snapshot(current, flag(Field::mac));
            completed(L"MAC", L"MAC");
        }
        // Use the latest verified values for every unselected field.
        const auto desired = restoredNetwork(current.network, fields);
        if (desired != current.network) {
            step = L"复核网络设置 / Recheck network settings";
            if (!validNetwork(desired, true))
                throw Failure{L"网络参数无效 / Invalid network settings"};
            if (!preflight || desired != planned)
                preflight = checkDestination(current, desired, stop);
            step = L"写入网络参数 / Write network settings";
            pendingAdc_ = completedAdc;
            try {
                stageNetwork(current, desired, std::move(*preflight), fields & networkFields, stop);
            } catch (...) {
                mayHaveWritten = pending_ && *pending_ == desired;
                throw;
            }
            completed(L"网络参数已发送", L"network settings sent");
        }
        if (pending_) {
            pendingAdc_ = completedAdc;
            snapshot(current, fields);
            const bool offLink = desired.gateway && ((desired.gateway ^ desired.endpoint.ip) & desired.mask);
            state(Phase::restartPending, pendingStatus(offLink));
        } else {
            snapshot(current, fields);
            state(Phase::ready, L"所选设置已恢复 / Selected settings restored");
        }
    } catch (const Failure& error) {
        throw Failure{details(error.message)};
    } catch (const Cancelled&) {
        throw Failure{details(L"已取消 / Cancelled")};
    }
}
}
