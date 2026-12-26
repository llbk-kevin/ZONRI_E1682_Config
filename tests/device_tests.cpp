#include "session.hpp"
#include "native.hpp"
#include "update.hpp"
#include "version.h"
#include "window.hpp"
#include <commctrl.h>

#include <algorithm>
#include <atomic>
#include <cstdlib>
#include <iostream>
#include <stdexcept>

using namespace e1682;
namespace {
void check(bool condition, const char* message) {
    if (!condition) throw std::runtime_error(message);
}
template<class Callback> void expectFailure(Callback callback) {
    try { callback(); } catch (const Failure&) { return; }
    throw std::runtime_error("expected protocol or network failure");
}

Bytes sample() {
    return {0xaa,0x55,0x2e,0x52,0xa4,0x26,0x20,0,0x14,0x23,0x45,0,0,0x6d,0x12,3,0x0d,
            192,168,0,22,0x70,0x17,192,168,0,1,255,255,255,0,0x80,0x7d,0xd7,0x53,0x97,0xd6,
            2,13,0,0x8a,2,0xde,0xad,0xbe,0xef};
}
void codec() {
    std::vector<Adapter> options{{{4, 101}, L"WLAN", 24, true, true, L"nic"},
                                 {{4, 102}, L"WLAN", 24, true, true, L"nic"}};
    check(adapterIndex(options, L"nic", 101) == 0 && adapterIndex(options, L"nic", 102) == 1, "retain selected IPv4 binding");
    options.erase(options.begin());
    check(adapterIndex(options, L"nic", 101) == 0 && adapterIndex(options, L"removed", 101) == -1, "renewed or removed interface");
    auto frame = sample();
    const auto info = decodeInfo(frame);
    check(info.hardware == Id{0x23,0x45,0,0}, "hardware fingerprint");
    check(info.network.endpoint == Endpoint{0xc0a80016, 6000}, "endpoint fields");
    check(info.network.gateway == 0xc0a80001 && info.network.mask == 0xffffff00, "gateway and mask offsets");
    check(info.boot == 13 && info.divider == 650 && info.range == 2, "ADC and counter");
    check(networkCommand(info.network) == Bytes{0xaa,0x55,0x1b,0xa0,0xa3,192,168,0,22,0x70,0x17,
          192,168,0,1,255,255,255,0,0x80,0x7d,0xd7,0x53,0x97,0xd6,0x55,0xaa}, "network frame");
    check(parseMac(L"02:7D:D7:53:97:D6").has_value() && !parseMac(L"01:7D:D7:53:97:D6"), "MAC validation");
    const auto subnet = parseSubnet(L"192.168.1.250/24");
    check(subnet && formatIp(subnet->first()) == L"192.168.1.1" &&
          formatIp(subnet->last()) == L"192.168.1.254", "CIDR bounds");
    check(parseRate(L"200") == 650 && parseRate(L"10") == 13000 && parseRate(L"62.5") == 2080 &&
          parseRate(L"123") == 1057 && formatRate(1057) == L"122.989593", "sample rate quantization");
    check(!parseRate(L"0") && !parseRate(L"1.9836") && !parseRate(L"200.16") && !parseRate(L"10.5.2"),
          "sample rate validation");
    for (unsigned divider = 650; divider <= 65535; ++divider)
        check(parseRate(formatRate(static_cast<std::uint16_t>(divider))) == divider, "sample rate readback round trip");
    check(validNetwork(info.network), "network validation");
    auto invalid = info.network;
    invalid.gateway = 0xc0a80101;
    check(!validNetwork(invalid), "reject off-subnet gateway");
    frame[4] = 0x91;
    expectFailure([&] { decodeInfo(frame); });
    expectFailure([&] { decodeInfo(std::span{frame}.first(11)); });
}

enum class MockMode {
    normal, badHeader, timeout, drops, configuration, failRate, networkRefresh, stagedReadback,
    dropMac, loseMacRead, dropNetwork, wrongMacOnApply, wrongPortAfterSave
};
class Mock {
public:
    explicit Mock(MockMode mode = MockMode::normal) : mode_(mode) {
        listener_ = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
        check(listener_ != INVALID_SOCKET, "create listener");
        sockaddr_in local{};
        local.sin_family = AF_INET;
        local.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        check(bind(listener_, reinterpret_cast<sockaddr*>(&local), sizeof(local)) == 0 &&
              listen(listener_, 4) == 0, "listen loopback");
        int length = sizeof(local);
        check(getsockname(listener_, reinterpret_cast<sockaddr*>(&local), &length) == 0, "get mock port");
        endpoint_ = {0x7f000001, ntohs(local.sin_port)};
        active_ = decodeInfo(sample()).network;
        active_.endpoint.port = 6011;
        staged_ = active_;
        if (configured()) { range_ = savedRange_ = 1; divider_ = savedDivider_ = 13000; }
        thread_ = std::jthread([this](std::stop_token stop) { serve(stop); });
    }
    ~Mock() {
        thread_.request_stop();
        thread_.join();
        closesocket(listener_);
    }
    Endpoint endpoint() const { return endpoint_; }
    unsigned connections() const { return connections_; }
    unsigned reads() const { return reads_.load(); }
    unsigned saves() const { return saves_.load(); }
    Network network() const { std::scoped_lock lock(settingsMutex_); return active_; }
    Network staged() const { std::scoped_lock lock(settingsMutex_); return staged_; }
    unsigned macRestores() const { return macRestores_; }
    unsigned networkWrites() const { return networkWrites_; }
    unsigned restarts() const { return restarts_; }
    void overrideNetwork(Endpoint endpoint, const Mac& mac) {
        std::scoped_lock lock(settingsMutex_);
        active_.endpoint = endpoint;
        active_.mac = mac;
        staged_ = active_;
        reportNetwork_ = true;
    }
    static constexpr Mac storedMac{0x02,0x10,0x20,0x30,0x40,0x52};
private:
    bool configured() const { return mode_ == MockMode::configuration || mode_ == MockMode::failRate || mode_ == MockMode::networkRefresh || mode_ == MockMode::stagedReadback || mode_ == MockMode::dropMac ||
        mode_ == MockMode::loseMacRead || mode_ == MockMode::dropNetwork; }
    void reply(SOCKET socket, const Bytes& frame, bool split = false) {
        const auto head = split ? 9u : static_cast<unsigned>(frame.size());
        send(socket, reinterpret_cast<const char*>(frame.data()), head, 0);
        if (split) {
            std::this_thread::sleep_for(25ms);
            send(socket, reinterpret_cast<const char*>(frame.data() + head),
                 static_cast<int>(frame.size() - head), 0);
        }
    }
    void serve(std::stop_token stop) {
        while (!stop.stop_requested()) {
            fd_set available;
            FD_ZERO(&available);
            FD_SET(listener_, &available);
            timeval delay{0, 50000};
            if (select(0, &available, nullptr, nullptr, &delay) <= 0) continue;
            const SOCKET client = accept(listener_, nullptr, nullptr);
            if (client == INVALID_SOCKET) continue;
            ++connections_;
            DWORD timeout = 100;
            setsockopt(client, SOL_SOCKET, SO_RCVTIMEO, reinterpret_cast<const char*>(&timeout), sizeof(timeout));
            Bytes buffer;
            bool restart = false;
            while (!stop.stop_requested() && !restart) {
                std::uint8_t data[256];
                const auto n = recv(client, reinterpret_cast<char*>(data), sizeof(data), 0);
                if (n < 0 && WSAGetLastError() == WSAETIMEDOUT) continue;
                if (n <= 0) break;
                buffer.insert(buffer.end(), data, data + n);
                while (buffer.size() >= 7 && buffer[2] >= 7 && buffer.size() >= buffer[2]) {
                    const unsigned size = buffer[2];
                    switch (buffer[3] | (buffer[4] << 8)) {
                    case 0xa452: {
                        const auto count = ++reads_;
                        if (mode_ == MockMode::timeout || (mode_ == MockMode::loseMacRead && macRestores_)) break;
                        if (mode_ == MockMode::drops && count > 1) {
                            restart = true;
                            break;
                        }
                        auto response = sample();
                        response[17] = 127;
                        response[18] = response[19] = 0;
                        response[20] = 1;
                        response[21] = static_cast<std::uint8_t>(endpoint_.port);
                        response[22] = static_cast<std::uint8_t>(endpoint_.port >> 8);
                        if (configured() || reportNetwork_) {
                            const auto wire = networkCommand(mode_ == MockMode::stagedReadback ? staged() : network());
                            std::copy_n(wire.begin()+5, 20, response.begin()+17);
                        }
                        response[37] = range_;
                        response[38] = boot_;
                        response[40] = static_cast<std::uint8_t>(divider_);
                        response[41] = static_cast<std::uint8_t>(divider_ >> 8);
                        if (mode_ == MockMode::badHeader) response[0] = 0x55;
                        if (mode_ == MockMode::wrongMacOnApply && range_ == 1) response[36] ^= 1;
                        if (mode_ == MockMode::wrongPortAfterSave && saves_) response[21] ^= 1;
                        reply(client, response, true);
                        break;
                    }
                    case 0xa3d1: reply(client, {0xaa,0x55,8,0xf5,0xfa,0x80,0x55,0xaa}); break;
                    case 0xa3e2:
                        if (mode_ == MockMode::networkRefresh) {
                            std::scoped_lock lock(settingsMutex_);
                            active_.gateway = staged_.gateway = 0xc0a80002;
                        }
                        range_ = buffer[5];
                        if (buffer[6] == 2) { savedRange_ = range_; ++saves_; }
                        break;
                    case 0xa3d0:
                        if (mode_ == MockMode::failRate) break;
                        divider_ = static_cast<std::uint16_t>(buffer[5] | (buffer[6] << 8));
                        if (buffer[7] == 2) { savedDivider_ = divider_; ++saves_; }
                        break;
                    case 0xa3a1: {
                        std::scoped_lock lock(settingsMutex_);
                        if (size == 11 && buffer[5] == 0x12 && buffer[6] == 0x34 && buffer[7] == 1 && buffer[8] == 0x1f) {
                            active_.mac = staged_.mac = storedMac;
                            ++macRestores_;
                            if (mode_ == MockMode::dropMac || mode_ == MockMode::loseMacRead) restart = true;
                        }
                        break;
                    }
                    case 0xa3a0: {
                        auto frame = sample();
                        if (size == 27) {
                            std::copy_n(buffer.begin()+5, 20, frame.begin()+17);
                            std::scoped_lock lock(settingsMutex_);
                            staged_ = decodeInfo(frame).network;
                            ++networkWrites_;
                            if (mode_ == MockMode::dropNetwork) restart = true;
                        }
                        break;
                    }
                    case 0xa4c0:
                        ++restarts_;
                        { std::scoped_lock lock(settingsMutex_); active_ = staged_; }
                        ++boot_;
                        range_ = savedRange_;
                        divider_ = savedDivider_;
                        restart = true;
                        break;
                    }
                    buffer.erase(buffer.begin(), buffer.begin() + size);
                }
            }
            closesocket(client);
        }
    }
    mutable std::mutex settingsMutex_;
    Network active_{}, staged_{};
    std::atomic<unsigned> macRestores_{}, networkWrites_{}, restarts_{};
    std::atomic<unsigned> connections_{};
    std::atomic<bool> reportNetwork_{};
    MockMode mode_;
    SOCKET listener_{};
    Endpoint endpoint_{};
    std::atomic<unsigned> reads_{}, saves_{};
    std::uint8_t range_{2}, savedRange_{2}, boot_{13};
    std::uint16_t divider_{650}, savedDivider_{650};
    std::jthread thread_;
};

void transport() {
    std::stop_source idle;
    for (auto mode : {MockMode::normal, MockMode::badHeader, MockMode::timeout}) {
        Mock mock(mode);
        Connection client;
        client.open(mock.endpoint(), {}, idle.get_token());
        if (mode == MockMode::normal) {
            const auto initial = client.info(idle.get_token());
            check(initial.id == Id{0x26, 0x20, 0, 0x14}, "fragmented read");
            check(client.echo(idle.get_token()), "validated echo");
            check(client.applyAdc(true, 1, initial.network, idle.get_token()).range == 1 && mock.saves() == 1,
                  "readback and flash command");
            check(client.applyAdc(false, *parseRate(L"123"), initial.network, idle.get_token()).divider == 1057 && mock.saves() == 2,
                  "rounded sample rate readback and flash command");
            check(mock.reads() == 5, "ADC changes added an extra read");
        } else {
            expectFailure([&] { client.info(idle.get_token(), 250ms); });
        }
    }
    Mock mock(MockMode::timeout);
    Connection client;
    std::stop_source cancel;
    client.open(mock.endpoint(), {}, cancel.get_token());
    const auto started = Clock::now();
    std::jthread interrupt([&] { std::this_thread::sleep_for(75ms); cancel.request_stop(); });
    try {
        client.info(cancel.get_token(), 2500ms);
        throw std::runtime_error("expected cancellation");
    } catch (const Cancelled&) {
        check(Clock::now() - started < 750ms, "cancel did not interrupt receive");
    }
}
Event waitEvent(Session& session, const std::function<bool(const Event&)>& predicate,
                std::chrono::milliseconds timeout) {
    const auto end = Clock::now() + timeout;
    while (Clock::now() < end) {
        for (const auto& event : session.drain())
            if (predicate(event)) return event;
        std::this_thread::sleep_for(20ms);
    }
    throw std::runtime_error("expected session event did not arrive");
}
void discoveryProgress() {
    auto ranges = recommendedSubnets(0xc0a80119);
    check(ranges.size() == 2 && ranges[0].base == 0xc0a80100 && ranges[1].base == 0xc0a80000,
          "local recommended subnet must be searched first");
    check(recommendedSubnets(0x0a000001)[0].base == 0xc0a80000, "default recommended order");
    check(parseIp(L" 192.168.0.022 ") == 0xc0a80016 && parseIp(L"192.168.0.010") == 0xc0a8000a &&
          !parseIp(L"192..0.1") && !parseIp(L"0xC0.168.0.1") && !parseIp(L"192.168.0.256") &&
          !parseIp(L"192.168.0.") && !parseIp(L"1.2.3.4.5"), "four decimal octets");
    check(parseSubnet(L"192.168.001.010/24")->base == 0xc0a80100, "decimal CIDR");

    Mock mock;
    Session session(false, [] {});
    auto checkScan = [&](std::vector<Subnet> subnets, unsigned total, bool cancelEarly) {
        session.startScan({}, mock.endpoint().port, subnets);
        unsigned previous = 0;
        bool connected = false, pollDuringScan = false, requestedStop = false;
        const auto start = Clock::now();
        while (Clock::now() - start < 40s) {
            for (const auto& event : session.drain()) {
                if (event.hit && !connected && !cancelEarly) {
                    session.submit(Job{Action::connect, event.hit->target});
                    connected = true;
                }
                if (event.info && previous > 24) pollDuringScan = true;
                if (event.kind != EventKind::progress) continue;
                const auto& p = event.progress;
                check(p.checked >= previous && p.checked <= previous + 1 &&
                      p.total == total, "continuous progress across subnets");
                previous = p.checked;
                if (p.finished) {
                    check(p.stopped == cancelEarly && (cancelEarly ? previous < total : previous == total),
                          "final or cancelled count");
                    if (!cancelEarly) {
                        check(pollDuringScan && p.found == 1, "session polled during ongoing scan");
                        check(Clock::now() - start >= 14ms * (total - 2), "new connections must be rate-limited");
                    }
                    return;
                }
                if (cancelEarly && !requestedStop && previous >= 3) {
                    session.stopScan();
                    requestedStop = true;
                }
            }
            std::this_thread::sleep_for(10ms);
        }
        throw std::runtime_error("scan progress deadline");
    };
    checkScan({{0x7f000000, 24}, {0x7f000100, 24}}, 508, false);
    const auto connections = mock.connections();
    auto rescan = [&](Adapter adapter, std::uint16_t port, std::vector<Subnet> ranges, unsigned total, unsigned found) {
        session.startScan(adapter, port, std::move(ranges));
        const auto done = waitEvent(session, [](const Event& e){ return e.kind == EventKind::progress && e.progress.finished; }, 22s);
        check(done.progress.checked == total && done.progress.found == found, "connected device discovery scope or count");
    };
    rescan({}, mock.endpoint().port, {{0x7f000000,24}}, 254, 1);
    rescan({}, mock.endpoint().port, {{0x7f000000,24},{0x7f000100,24}}, 508, 1);
    Adapter other{};
    other.key = L"different-interface";
    rescan(other, mock.endpoint().port, {{mock.endpoint().ip,32}}, 1, 0);
    rescan({}, mock.endpoint().port == 6000 ? 6001 : 6000, {{mock.endpoint().ip,32}}, 1, 0);
    rescan({}, mock.endpoint().port, {{0x7f000002,32}}, 1, 0);
    check(mock.connections()==connections, "rescan opened a second socket to the configured board");
    checkScan({{0x7f000000, 24}}, 254, true);
    waitEvent(session, [](const Event& e) { return e.info.has_value(); }, 2s);
}


class TestNetwork : public NetworkService {
public:
    MacCandidates candidates{};
    std::atomic<unsigned> selected{}, pins{}, updates{}, preflights{};
    std::atomic<bool> collecting{};
    std::wstring unavailable;
    bool stall{};
    std::optional<Binding> probeBinding;

    Binding acquire(const Adapter&, Subnet, Ip, unsigned& handle) override {
        if (!probeBinding) throw std::runtime_error("unexpected IPv4 alias");
        handle = 1;
        return *probeBinding;
    }
    void renew(unsigned) override {}
    void release(unsigned) noexcept override {}
    MacCandidates collect(Binding, Ip target, std::stop_token stop) override {
        check(target == factoryIp, "capture only the factory IP");
        collecting = true;
        if (stall) pause(stop, 3s);
        if (!unavailable.empty()) throw Failure{unavailable};
        return candidates;
    }
    unsigned pin(Binding, Endpoint, const Mac& mac) override {
        const auto same = std::ranges::find(candidates.values, mac);
        check(same != candidates.values.end() && !selected, "native mapping is serialized");
        ++pins;
        return selected = static_cast<unsigned>(same - candidates.values.begin() + 1);
    }
    void checkPin(Binding, Endpoint target, const Mac&, unsigned owned) override {
        check(target.ip == factoryIp && (!owned || owned == selected), "preflight on the correct link lease");
        ++preflights;
        if (!unavailable.empty()) throw Failure{unavailable};
    }
    void renewPin(unsigned handle) override {
        check(handle == selected, "renew same mapping");
        ++updates;
    }
    void releasePin(unsigned handle) override {
        check(handle == selected, "release same mapping");
        selected = 0;
    }
};

void nativeSessionTests() {
    TestNetwork backend;
    std::array<std::unique_ptr<Mock>, 8> boards;
    std::array<Mac, 8> all{};
    constexpr std::uint16_t testPort = 6011;
    for (unsigned index = 0; index < all.size(); ++index) {
        all[index] = Mac{2, 0, 0, 0, 0, static_cast<std::uint8_t>(10 + index)};
        backend.candidates.values[index] = all[index];
        boards[index] = std::make_unique<Mock>(index == 6 ? MockMode::badHeader :
                                              index == 7 ? MockMode::timeout : MockMode::configuration);
        boards[index]->overrideNetwork(Endpoint{factoryIp, testPort}, index == 5 ? all[4] : all[index]);
    }
    backend.candidates.size = static_cast<unsigned>(all.size());
    backend.candidates.unverified = 2;
    std::atomic<unsigned> ordinary{};
    auto map = [&](Connection& connection, Endpoint endpoint, Binding, std::stop_token stop) {
        if (endpoint.port != testPort) throw Failure{L"目标无法连接 / Target unreachable"};
        const auto selected = backend.selected.load();
        if (!selected) {
            ++ordinary;
            throw Failure{L"模拟普通 TCP 超时 / Simulated ordinary TCP timeout"};
        }
        check(selected <= boards.size(), "mock routes only a pinned peer");
        connection.open(boards[selected - 1]->endpoint(), {}, stop);
    };
    constexpr Subnet narrow{factoryIp, 32}; // Exercise the isolated production endpoint.
    Session session(true, [] {}, &backend, map);
    session.startScan({}, testPort, {narrow});
    std::set<Mac> verified;
    auto done = waitEvent(session, [&](const Event& e) {
        if (e.hit) {
            check(e.hit->target.directed && e.hit->target.expectedMac == e.hit->info.network.mac,
                  "each verified board has a directed result");
            verified.insert(e.hit->info.network.mac);
        }
        return e.kind == EventKind::progress && e.progress.finished;
    }, 13s);
    check(ordinary == 1 && done.progress.checked == 1 && done.progress.total == 1 && done.progress.found == 5 &&
          verified.size() == 5 && done.progress.nativeNote.find(L"5") != std::wstring::npos && !backend.selected,
          "five verified boards, deduplication and bounded rejection of five other candidates");

    Target selected{{factoryIp, testPort}, {}, narrow, all[1], true};
    session.submit(Job{Action::connect, selected});
    auto read = waitEvent(session, [](const Event& e) { return e.info.has_value(); }, 4s);
    check(read.info->network.mac == all[1] && backend.selected == 2, "selected MAC opens the right board");
    session.startScan({}, testPort, {narrow});
    done = waitEvent(session, [](const Event& e) { return e.kind == EventKind::progress && e.progress.finished; }, 4s);
    check(done.progress.found == 1 && done.progress.nativeNote.find(L"deferred") != std::wstring::npos,
          "same IP is deferred while the selected board is connected");
    read = waitEvent(session, [](const Event& e) { return e.info.has_value(); }, 3s);
    check(read.info->network.mac == all[1], "ongoing readback still uses the selected peer");
    selected.expectedMac = all[2];
    session.submit(Job{Action::connect, selected});
    read = waitEvent(session, [](const Event& e) { return e.info.has_value(); }, 4s);
    check(read.info->network.mac == all[2] && read.target && read.target->expectedMac == all[2] &&
          backend.selected == 3, "switch releases the old mapping and reports the new verified target");
    selected.expectedMac = all[5]; // Peer replies as a different board.
    session.submit(Job{Action::connect, selected});
    auto failure = waitEvent(session, [](const Event& e) { return e.kind == EventKind::state && e.phase == Phase::offline; }, 5s);
    check(failure.text.find(L"does not match") != std::wstring::npos && !backend.selected && !boards[5]->networkWrites(),
          "switch on identity mismatch goes offline and releases the mapping");
    selected.expectedMac = all[1];
    session.submit(Job{Action::connect, selected});
    waitEvent(session, [](const Event& e) { return e.kind == EventKind::state && e.phase == Phase::ready; }, 4s);
    selected.endpoint.port = testPort + 1;
    session.submit(Job{Action::connect, selected});
    failure = waitEvent(session, [](const Event& e) { return e.kind == EventKind::state && e.phase == Phase::offline; }, 5s);
    check(failure.text.find(L"unreachable") != std::wstring::npos && !backend.selected &&
          failure.path == LinkPath::none && !boards[1]->networkWrites(),
          "unreachable switch goes offline without reopening the original peer");

    // Even the successful TCP fallback uses a loopback socket. Never probe the physical factory IP.
    auto ordinaryBoard = [&](Connection& c, Endpoint ep, Binding, std::stop_token stop) {
        if (ep != Endpoint{factoryIp, testPort}) throw Failure{L"Unexpected test endpoint"};
        c.open(boards.front()->endpoint(), {}, stop);
    };
    for (const auto* cause : {L"系统 netsh 不可用 / System netsh unavailable",
                              L"提供程序不可用 / Provider unavailable",
                              L"Windows ETW/TDH 组件不可用 / Windows ETW/TDH components unavailable",
                              L"网络权限助手已断开 / Privileged network helper disconnected"}) {
        TestNetwork unavailable;
        unavailable.unavailable = cause;
        Session fallback(true, [] {}, &unavailable, ordinaryBoard);
        fallback.startScan({}, testPort, {narrow});
        done = waitEvent(fallback, [](const Event& e) { return e.kind == EventKind::progress && e.progress.finished; }, 4s);
        check(done.progress.checked == 1 && done.progress.found == 1 &&
              done.progress.nativeNote.find(std::wstring(cause).substr(std::wstring(cause).find(L" / ") + 3)) != std::wstring::npos,
              "optional native capability failure keeps ordinary TCP progress and diagnostic");
    }

    TestNetwork slow;
    slow.stall = true;
    Session stopped(true, [] {}, &slow, ordinaryBoard);
    stopped.startScan({}, testPort, {narrow});
    const auto end = Clock::now() + 4s;
    while (!slow.collecting && Clock::now() < end) pause({}, 20ms);
    check(slow.collecting, "native phase started before cancellation");
    stopped.stopScan();
    done = waitEvent(stopped, [](const Event& e) { return e.kind == EventKind::progress && e.progress.finished; }, 2s);
    check(done.progress.stopped && done.progress.checked == 1 && !slow.pins, "cancel native phase without losing count");
}


void windowSwitchTests() {
    TestNetwork helper;
    helper.probeBinding = Binding{0, 0x7f000001};
    Mock initial(MockMode::configuration), a(MockMode::configuration), b(MockMode::configuration);
    const auto port = initial.endpoint().port;
    const Endpoint unique{0xc0a801f7, port}, shared{factoryIp, port};
    constexpr Mac initialMac{2,0,0,0,0,30}, aMac{2,0,0,0,0,31}, bMac{2,0,0,0,0,32};
    initial.overrideNetwork(unique, initialMac);
    a.overrideNetwork(shared, aMac);
    b.overrideNetwork(shared, bMac);
    helper.candidates.values[0] = aMac;
    helper.candidates.values[1] = bMac;
    helper.candidates.values[2] = {2,0,0,0,0,33};
    helper.candidates.size = 3;
    std::atomic<bool> aUnavailable{}, lastProbe{};
    auto open = [&](Connection& connection, Endpoint endpoint, Binding, std::stop_token stop) {
        if (endpoint == unique) {
            connection.open(initial.endpoint(), {}, stop);
            return;
        }
        if (endpoint == shared && helper.selected == 1) {
            if (aUnavailable) throw Failure{L"模拟目标离线 / Simulated target offline"};
            connection.open(a.endpoint(), {}, stop);
            return;
        }
        if (endpoint == shared && helper.selected == 2) {
            connection.open(b.endpoint(), {}, stop);
            return;
        }
        if (endpoint == shared && helper.selected == 3) {
            lastProbe = true;
            pause(stop, 3s);
        }
        throw Failure{L"模拟目标离线 / Simulated target offline"};
    };
    HWND window{};
    const DWORD uiThread = GetCurrentThreadId();
    std::exception_ptr error;
    auto wait = [](auto condition, const char* message, Clock::duration timeout = 5s) {
        const auto deadline = Clock::now() + timeout;
        for (; Clock::now() < deadline; pause({}, 15ms)) if (condition()) return;
        throw std::runtime_error(message);
    };
    std::jthread driver([&] {
        try {
            wait([&] {
                EnumThreadWindows(uiThread, [](HWND candidate, LPARAM param) -> BOOL {
                    if (!GetDlgItem(candidate, 109)) return TRUE;
                    *reinterpret_cast<HWND*>(param) = candidate;
                    return FALSE;
                }, reinterpret_cast<LPARAM>(&window));
                return window != nullptr;
            }, "start simulated switch window");
            auto input = [&](int id, const std::wstring& value) { SetDlgItemTextW(window, id, value.c_str()); };
            const auto text = [&](int id) {
                wchar_t value[128]{};
                GetDlgItemTextW(window,id,value,std::size(value));
                return std::wstring(value);
            };
            const auto command = [&](int id, int code = 0) {
                SendMessageW(window,WM_COMMAND,MAKEWPARAM(id,code),reinterpret_cast<LPARAM>(GetDlgItem(window,id)));
            };
            const auto status = [&](int pane) {
                wchar_t value[1024]{};
                SendDlgItemMessageW(window,112,SB_GETTEXTW,pane + 1,reinterpret_cast<LPARAM>(value));
                return std::wstring(value);
            };
            HWND list = GetDlgItem(window,106);
            const auto activate = [&](int row, bool keyboard = false) {
                NMITEMACTIVATE note{};
                note.hdr = {list,106,static_cast<UINT>(keyboard ? NM_RETURN : NM_DBLCLK)};
                note.iItem = row;
                if (keyboard) ListView_SetItemState(list,row,LVIS_SELECTED,LVIS_SELECTED);
                SendMessageW(window,WM_NOTIFY,106,reinterpret_cast<LPARAM>(&note));
            };
            command(501);
            input(107,formatIp(unique.ip));
            input(108,std::to_wstring(port));
            command(109);
            wait([&]{return text(120)==formatHex(initialMac) && text(109)==L"Disconnect";},"initial TCP board");
            SendDlgItemMessageW(window,101,CB_SETCURSEL,2,0);
            command(101,CBN_SELCHANGE);
            input(102,L"192.168.1.248/30");
            input(103,std::to_wstring(port));
            command(104);
            wait([&]{return ListView_GetItemCount(list)==2 && lastProbe;}, "two results while search is active", 10s);
            check(text(104)==L"Stop search" && text(120)==formatHex(initialMac),"scan and current readback overlap");
            const auto checkProgress = [&] {
                RECT running{}, idle{};
                GetWindowRect(GetDlgItem(window,130), &running);
                GetWindowRect(GetDlgItem(window,136), &idle);
                check(!IsRectEmpty(&running) && EqualRect(&running, &idle), "progress bounds during search");
            };
            checkProgress();
            RECT outer{};
            GetWindowRect(window, &outer);
            SendMessageW(window, WM_ENTERSIZEMOVE, 0, 0);
            SetWindowPos(window, nullptr, 0, 0, outer.right - outer.left + 120, outer.bottom - outer.top,
                         SWP_NOMOVE | SWP_NOACTIVATE | SWP_NOZORDER);
            SendMessageW(window, WM_EXITSIZEMOVE, 0, 0);
            checkProgress();
            activate(1);
            wait([&]{return text(120)==formatHex(bMac) && text(109)==L"Disconnect";},"switch during search");
            check(ListView_GetItemCount(list)==2,"switch retains search rows");
            const auto connected = b.connections();
            activate(1);
            check(text(109)==L"Disconnect" && b.connections()==connected,"same row keeps existing TCP link");
            const auto currentRate = text(127);
            input(127,L"62.5");
            activate(0,true);
            check(text(120)==formatHex(bMac) && text(127)==L"62.5" &&
                  status(0).find(L"Apply the current device")!=std::wstring::npos,"edited form blocks keyboard switching");
            input(127,currentRate);
            aUnavailable = true;
            activate(0,true);
            check(text(109)==L"Connecting…" && text(120).empty() && text(144)==L"—",
                  "switch clears old form while connecting");
            wait([&]{return text(109)==L"Connect" && status(0).find(L"Simulated target offline")!=std::wstring::npos;},
                 "failed switch returns to waiting");
            check(text(107)==formatIp(shared.ip) && text(108)==std::to_wstring(port) &&
                  text(120).empty() && text(127).empty() && text(144)==L"—" && status(3).empty() &&
                  b.connections()==connected && !helper.selected,"failed switch retains target, leaves no old session or lease");
            aUnavailable = false;
            command(109);
            wait([&]{return text(120)==formatHex(aMac) && text(109)==L"Disconnect";},"retry verifies the same MAC");
            check(!a.networkWrites() && !b.networkWrites() && !initial.networkWrites(),"switch never writes configuration");
        } catch (...) { error = std::current_exception(); }
        if (window) PostMessageW(window,WM_CLOSE,0,0);
        else PostThreadMessageW(uiThread,WM_QUIT,1,0);
    });
    AboutActions about{};
    const int result = runWindow(GetModuleHandleW(nullptr),SW_HIDE,true,&helper,about,open);
    driver.join();
    if (error) std::rethrow_exception(error);
    check(result==0 && !helper.selected,"test window releases active mapping");
}

void stagedNetworkReadback() {
    Mock mock(MockMode::stagedReadback);
    const auto original = mock.network();
    auto changed = original;
    changed.endpoint.ip = 0xc0a800f8;
    Session session(false, [] {}, nullptr, [&](Connection& connection, Endpoint endpoint, Binding, std::stop_token stop) {
        if (endpoint != mock.network().endpoint) throw Failure{L"Connecting to inactive simulated address"};
        connection.open(mock.endpoint(), {}, stop);
    });
    const Target selected{original.endpoint, {}, {}, original.mac};
    const auto ready = [](const Event& event) {
        return event.kind == EventKind::state && event.phase == Phase::ready;
    };
    const auto pending = [](const Event& event) {
        return event.kind == EventKind::state && event.phase == Phase::restartPending;
    };
    session.submit(Job{Action::connect, selected});
    waitEvent(session, ready, 3s);
    session.submit(Job{Action::network, {}, 0, changed, flag(Field::ip)});
    waitEvent(session, pending, 4s);
    check(mock.staged() == changed && mock.network() == original, "stage without activating the network");
    const unsigned connections = mock.connections();
    session.submit(Job{Action::connect, {changed.endpoint, {}, {}, original.mac}});
    waitEvent(session, pending, 3s);
    check(mock.connections() == connections && !mock.restarts(), "pending network settings retain the old session");
    const auto polled = waitEvent(session, [](const Event& event) { return event.info.has_value(); }, 3s);
    check(polled.info->network == original, "staged readback retains the active endpoint while polling");
    session.cancel();
    waitEvent(session, [](const Event& event) { return event.kind == EventKind::state && event.phase == Phase::offline; }, 3s);
    session.submit(Job{Action::connect, selected});
    waitEvent(session, pending, 4s);
    session.submit(Job{Action::restart});
    const auto verified = waitEvent(session, [](const Event& event) { return event.info && event.info->boot == 14; }, 8s);
    check(verified.info->network == changed, "restart verifies the requested address and original MAC");
}
void restoreTests() {
    auto attach = [](Mock& mock, TestNetwork* backend = nullptr) {
        return std::make_unique<Session>(backend != nullptr, [] {}, backend,
            [&mock](Connection& c, Endpoint endpoint, Binding, std::stop_token stop) {
                if (endpoint != mock.network().endpoint) throw Failure{L"Wrong mock endpoint"};
                c.open(mock.endpoint(), {}, stop);
            });
    };
    auto connect = [](Session& s, Endpoint ep) {
        s.submit(Job{Action::connect, {ep}});
        waitEvent(s, [](const Event& e) { return e.kind == EventKind::state && e.phase == Phase::ready; }, 3s);
    };
    auto recover = [](Session& s, Fields fields) {
        Job j{Action::restore};
        j.fields = fields;
        s.submit(j);
    };
    Mock mock(MockMode::configuration);
    TestNetwork backend;
    backend.candidates.values[0] = mock.network().mac;
    auto session = attach(mock, &backend);
    const auto old = mock.network();
    connect(*session, old.endpoint);
    recover(*session, flag(Field::ip));
    auto pending = waitEvent(*session, [](const Event& e){ return e.kind == EventKind::state && e.phase == Phase::restartPending; }, 4s);
    auto wanted = old;
    wanted.endpoint.ip = 0xc0a801fa;
    check(mock.staged() == wanted && pending.text.find(L"outside") != pending.text.npos, "only selected IP restored, gateway retained");
    session->submit(Job{Action::restart});
    waitEvent(*session, [](const Event& e){ return e.kind == EventKind::state && e.phase == Phase::ready; }, 8s);
    check(mock.network() == wanted, "reconnected to changed IP with original MAC");
    const auto accepts = mock.connections();
    session->startScan({}, wanted.endpoint.port, {{wanted.endpoint.ip,32}});
    const auto scan = waitEvent(*session, [](const Event& e){ return e.kind==EventKind::progress && e.progress.finished; }, 3s);
    check(scan.progress.found==1 && scan.progress.checked==1 && mock.connections()==accepts, "verified moved endpoint rediscovered");
    Mock local(MockMode::configuration);
    auto isolated = attach(local);
    connect(*isolated, local.network().endpoint);
    wanted = local.network();
    recover(*isolated, flag(Field::mac) | flag(Field::port) | flag(Field::range) | flag(Field::rate));
    waitEvent(*isolated, [](const Event& e){ return e.kind == EventKind::state && e.phase == Phase::restartPending; }, 8s);
    wanted.endpoint.port = 6000;
    wanted.mac = Mock::storedMac;
    check(local.staged() == wanted && local.macRestores() == 1 && local.networkWrites() == 1,
        "stored MAC read before combined network write");
    isolated->submit(Job{Action::restart});
    auto after = waitEvent(*isolated, [](const Event& e){ return e.info && e.info->boot == 14; }, 9s);
    check(after.info->network == wanted && after.info->range == 2 && after.info->divider == 650, "combined restore verified after reboot");
    recover(*isolated, flag(Field::mac));
    waitEvent(*isolated, [](const Event& e){ return e.kind == EventKind::state && e.phase == Phase::restartPending; }, 4s);
    check(local.macRestores() == 2 && local.networkWrites() == 1, "MAC-only restore uses dedicated command");
    Mock refreshed(MockMode::networkRefresh);
    auto another = attach(refreshed);
    connect(*another, refreshed.network().endpoint);
    recover(*another, flag(Field::range));
    waitEvent(*another, [](const Event& e){ return e.kind == EventKind::state && e.phase == Phase::ready; }, 4s);
    check(refreshed.networkWrites() == 0 && refreshed.network().gateway == 0xc0a80002,
          "ADC-only restore preserves independent network changes reported in the readback");
    Mock broken(MockMode::failRate);
    auto failing = attach(broken);
    connect(*failing, broken.network().endpoint);
    recover(*failing, flag(Field::range) | flag(Field::rate) | flag(Field::mac));
    auto failed = waitEvent(*failing, [](const Event& e){ return e.kind == EventKind::state && e.phase == Phase::offline; }, 5s);
    check(failed.text.find(L"Completed range; Restore sample rate failed") != failed.text.npos &&
          broken.macRestores() == 0 && broken.networkWrites() == 0, "completed and failed steps reported, later steps skipped");
}
void sharedFactoryTests() {
    const auto phase = [](Session& session, Phase state) {
        return waitEvent(session, [state](const Event& event) { return event.kind == EventKind::state && event.phase == state; }, 13s);
    };
    const auto restore = [](Session& session, Fields fields) {
        Job job{Action::restore};
        job.fields = fields;
        session.submit(job);
    };
    const auto write = [](Session& session, const Network& network) {
        Job job{Action::network};
        job.network = network;
        session.submit(job);
    };
    Mock incoming(MockMode::dropMac);
    Mock other(MockMode::configuration);
    const Endpoint shared{factoryIp, 6000};
    const Mac otherMac{2,0,0,0,0,25};
    const auto old = incoming.network();
    other.overrideNetwork(shared, otherMac);
    TestNetwork helper;
    helper.candidates.values[0] = Mock::storedMac;
    helper.candidates.values[1] = otherMac;
    std::atomic<bool> wrong{};
    const auto open = [&](Connection& connection, Endpoint endpoint, Binding, std::stop_token stop) {
        if (endpoint == shared) {
            check(helper.selected == 1, "shared restart and retry must use expected MAC");
            connection.open(wrong ? other.endpoint() : incoming.endpoint(), {}, stop);
        } else {
            check(endpoint == incoming.network().endpoint, "same physical source endpoint");
            connection.open(incoming.endpoint(), {}, stop);
        }
    };
    {
        Session denied(false, [] {}, nullptr, open);
        denied.submit(Job{Action::connect, {old.endpoint}});
        phase(denied, Phase::ready);
        restore(denied, 127);
        check(phase(denied, Phase::ready).text.find(L"privileged network helper") != std::wstring::npos &&
              incoming.networkWrites() == 0 && incoming.macRestores() == 0 && incoming.saves() == 0,
              "reject full restore before any writes without helper");
    }
    Session session(true, [] {}, &helper, open);
    session.submit(Job{Action::connect, {old.endpoint}});
    check(phase(session, Phase::ready).path == LinkPath::tcp, "plain TCP path reported");
    helper.unavailable = L"目标已有静态邻居映射 / Target already has a static neighbor entry";
    restore(session, 127);
    check(phase(session, Phase::ready).text.find(L"static neighbor") != std::wstring::npos &&
          incoming.networkWrites() == 0 && incoming.macRestores() == 0 && incoming.saves() == 0,
          "helper protection failure happens before writing any field");
    helper.unavailable.clear();
    restore(session, 127);
    check(phase(session, Phase::restartPending).text.find(L"factory IP can be shared") != std::wstring::npos &&
          incoming.network() == Network{old.endpoint,old.gateway,old.mask,Mock::storedMac} &&
          incoming.staged().endpoint == shared && incoming.staged().mac == Mock::storedMac &&
          incoming.saves() == 2 && incoming.macRestores() == 1 && incoming.networkWrites() == 1,
          "full restore confirms a changed MAC after TCP loss and stages the network last");
    helper.unavailable = L"网络权限助手已断开 / Privileged network helper disconnected";
    session.submit(Job{Action::restart});
    check(phase(session, Phase::restartPending).text.find(L"failed before restart") != std::wstring::npos &&
          !incoming.restarts(), "a lost helper blocks reboot while the original address is usable");
    helper.unavailable.clear();
    wrong = true;
    session.submit(Job{Action::restart});
    const auto failed = phase(session, Phase::offline);
    check(failed.text.find(L"does not match") != std::wstring::npos && failed.text.find(formatHex(Mock::storedMac)) != std::wstring::npos &&
          !helper.selected && !other.networkWrites() && !other.restarts(),
          "wrong MAC stops verification without touching the other board");
    wrong = false;
    session.submit(Job{Action::connect, {shared}});
    check(phase(session, Phase::ready).path == LinkPath::directed && helper.selected == 1,
          "manual retry keeps the directed target and verifies original board");
    const auto beforeGuard = incoming.saves();
    restore(session, flag(Field::mac) | flag(Field::range));
    check(phase(session, Phase::ready).text.find(L"unique IP") != std::wstring::npos &&
          incoming.saves() == beforeGuard && incoming.macRestores() == 1,
          "shared source rejects even a previously known stored MAC before any writes");
    restore(session, flag(Field::rate));
    check(phase(session, Phase::ready).path == LinkPath::directed && incoming.saves() == beforeGuard + 1,
          "safe individual restoration remains available on the shared source");
    auto independent = incoming.network();
    independent.endpoint = old.endpoint;
    independent.gateway = old.gateway;
    write(session, independent);
    phase(session, Phase::restartPending);
    session.submit(Job{Action::restart});
    check(phase(session, Phase::ready).path == LinkPath::tcp && !helper.selected,
          "move the selected MAC away from the shared address via TCP after reboot");
    auto factory = restoredNetwork(independent, flag(Field::ip) | flag(Field::gateway) | flag(Field::port));
    write(session, factory);
    phase(session, Phase::restartPending);
    session.cancel();
    check(phase(session, Phase::offline).text.find(L"pending verification") != std::wstring::npos,
          "cancel preserves known source, target and MAC");
    session.submit(Job{Action::connect, {independent.endpoint}});
    phase(session, Phase::restartPending);
    session.submit(Job{Action::restart});
    check(phase(session, Phase::ready).path == LinkPath::directed && !other.networkWrites(),
          "manual factory IP follows the same rule and verification");
    session.cancel();
    phase(session, Phase::offline);

    {
        Session sharedPeer(true, [] {}, &helper, [&](Connection& connection, Endpoint, Binding, std::stop_token stop) {
            check(helper.selected == 2, "select the other peer by MAC");
            connection.open(other.endpoint(), {}, stop);
        });
        sharedPeer.submit(Job{Action::connect, {shared, {}, {}, otherMac, true}});
        phase(sharedPeer, Phase::ready);
        restore(sharedPeer, flag(Field::mac));
        check(phase(sharedPeer, Phase::ready).text.find(L"unique IP") != std::wstring::npos &&
              !other.macRestores(), "shared source with different stored MAC is blocked as well");
    }
    {
        Mock combination(MockMode::configuration);
        Session partial(true, [] {}, &helper, [&](Connection& connection, Endpoint, Binding, std::stop_token stop) {
            connection.open(combination.endpoint(), {}, stop);
        });
        const auto before = combination.network();
        partial.submit(Job{Action::connect, {before.endpoint}});
        phase(partial, Phase::ready);
        restore(partial, flag(Field::ip) | flag(Field::gateway));
        phase(partial, Phase::restartPending);
        check(combination.staged() == restoredNetwork(before, flag(Field::ip) | flag(Field::gateway)) &&
              !combination.macRestores() && !combination.saves(), "restore IP plus gateway preserves all other fields");
    }

    Mock uncertain(MockMode::loseMacRead);
    Session unresolved(false, [] {}, nullptr, [&](Connection& connection, Endpoint, Binding, std::stop_token stop) {
        connection.open(uncertain.endpoint(), {}, stop);
    });
    unresolved.submit(Job{Action::connect, {uncertain.network().endpoint}});
    phase(unresolved, Phase::ready);
    restore(unresolved, flag(Field::mac) | flag(Field::port));
    const auto uncertainResult = phase(unresolved, Phase::offline);
    check(uncertainResult.text.find(L"this step is unverified") != std::wstring::npos &&
          uncertainResult.text.find(L"original endpoint") != std::wstring::npos &&
          uncertain.macRestores() == 1 && !uncertain.networkWrites(),
          "lost MAC readback preserves its original endpoint and stops before network write");

    Mock interrupted(MockMode::dropNetwork);
    Session dropped(false, [] {}, nullptr, [&](Connection& connection, Endpoint, Binding, std::stop_token stop) {
        connection.open(interrupted.endpoint(), {}, stop);
    });
    dropped.submit(Job{Action::connect, {interrupted.network().endpoint}});
    phase(dropped, Phase::ready);
    auto future = interrupted.network();
    ++future.endpoint.port;
    write(dropped, future);
    const auto intent = waitEvent(dropped, [](const Event& event) { return event.pending && event.uncertain; }, 4s);
    check(intent.pending == future && intent.previous == interrupted.network(), "target and source retained before send");
    check(phase(dropped, Phase::offline).text.find(L"pending verification") != std::wstring::npos &&
          interrupted.networkWrites() == 1, "connection loss after send retains pending stage");
}
void updateTests() {
    auto compare = [](std::string_view tag) {
        return compareRelease("0.3.0", std::string(R"({"assets":[{"tag_name":"v9.0.0"}],"tag_name":")") +
            std::string(tag) + R"("})").state;
    };
    check(compare("v0.3.0") == UpdateState::current && compare("v0.10.0") == UpdateState::newer &&
          compare("v0.2.1") == UpdateState::ahead && compare("v0.3.1-rc") == UpdateState::failed &&
          compareRelease("0.3.0","{}").state == UpdateState::failed, "release version comparison");
    check(ScanSettings{}.valid() && !ScanSettings{65,14}.valid() && !ScanSettings{48,13}.valid() &&
          ScanSettings{64,1000}.valid() && !ScanSettings{0,42}.valid(), "search parameter boundaries");
}
void worker() {
    for (auto mode : {MockMode::wrongMacOnApply, MockMode::wrongPortAfterSave}) {
        Mock mock(mode);
        Session session(false, [] {});
        session.submit(Job{Action::connect, {mock.endpoint()}});
        waitEvent(session, [](const Event& e) {return e.kind == EventKind::state && e.phase == Phase::ready;}, 2s);
        const bool saved = mode == MockMode::wrongPortAfterSave;
        Job job{saved ? Action::rate : Action::range};
        job.value = saved ? 13000 : 1;
        session.submit(job);
        const auto result = waitEvent(session, [](const Event& e) {
            return e.kind == EventKind::state && (e.phase == Phase::offline || e.phase == Phase::ready);
        }, 4s);
        check(result.phase == Phase::offline && mock.saves() == (saved ? 1u : 0u) &&
              result.text.find(saved ? L"result unverified" : L"save not sent") != std::wstring::npos,
              "ADC mismatch saved to Flash or reported success");
    }
    for (bool wrongIp : {true, false}) {
        Mock mock;
        auto advertised = mock.endpoint();
        if (wrongIp) advertised.ip = 0x7f000002;
        else advertised.port = advertised.port == 6000 ? 6001 : 6000;
        mock.overrideNetwork(advertised, mock.network().mac);
        Session session(false, [] {});
        session.submit(Job{Action::connect, {mock.endpoint()}});
        const auto result = waitEvent(session, [](const Event& e) {
            return e.info || (e.kind == EventKind::state && (e.phase == Phase::offline || e.phase == Phase::ready));
        }, 3s);
        check(!result.info && result.phase == Phase::offline &&
              result.text.find(L"endpoint") != std::wstring::npos && mock.reads() == 1,
              "first manual read accepted an unexpected IP or port");
    }
    {
        Mock mock;
        Session session(false, [] {});
        session.startScan({}, mock.endpoint().port, {{mock.endpoint().ip, 32}});
        waitEvent(session, [&](const Event& event) {
            return event.hit && event.hit->target.endpoint == mock.endpoint();
        }, 2s);
        session.submit(Job{Action::connect, {mock.endpoint()}});
        waitEvent(session, [](const Event& e) { return e.kind == EventKind::state && e.phase == Phase::ready; }, 2s);
        check(waitEvent(session, [](const Event& e) { return e.info.has_value(); }, 2s).info->boot == 13 &&
              mock.reads() >= 3, "automatic device polling");
        session.submit(Job{Action::restart});
        check(waitEvent(session, [](const Event& e) { return e.info && e.info->boot == 14; }, 8s).info->range == 2,
              "restart and identity-verified reconnection");
        session.cancel();
        waitEvent(session, [](const Event& e) { return e.kind == EventKind::state && e.phase == Phase::offline; }, 2s);
    }
    {
        Mock mock(MockMode::drops);
        Session session(false, [] {});
        session.submit(Job{Action::connect, {mock.endpoint()}});
        waitEvent(session, [](const Event& e) { return e.kind == EventKind::state && e.phase == Phase::offline; }, 4s);
    }
}

bool same(const Info& a, const Info& b) {
    return a.id == b.id && a.hardware == b.hardware && a.firmware == b.firmware &&
           a.network.mac == b.network.mac;
}
void restartAndRead(Connection& client, Endpoint endpoint, Info& info, Binding binding = {}) {
    client.restart({});
    pause({}, 5200ms);
    for (int attempt = 0; attempt < 6; ++attempt) {
        try {
            client.open(endpoint, binding, {});
            info = client.info({});
            return;
        } catch (const Failure&) {
            pause({}, 550ms);
        }
    }
    throw Failure{L"Hardware did not reconnect: " + formatEndpoint(endpoint)};
}
void hardware(Endpoint original) {
    const Endpoint alternate{original.ip, static_cast<std::uint16_t>(original.port == 6001 ? 6002 : 6001)};
    Connection client;
    client.open(original, {}, {});
    const auto initial = client.info({});
    check(initial.network.endpoint == original && client.echo({}), "hardware baseline");
    auto baseline = initial;
    restartAndRead(client, original, baseline);
    check(same(initial, baseline) && initial.boot != baseline.boot && initial.network == baseline.network,
          "persisted hardware baseline");
    for (int i = 0; i < 3; ++i) {
        pause({}, 1s);
        check(client.info({}).network == baseline.network, "periodic hardware readback");
    }
    const std::uint16_t divider = baseline.divider == 13000 ? 26000 : 13000;
    const std::uint16_t range = baseline.range == 1 ? 2 : 1;
    Info updated = baseline;
    Connection collision;
    bool portBusy = false;
    try { collision.open(alternate, {}, {}, 650ms); portBusy = true; } catch (const Failure&) {}
    check(!portBusy, "alternate port is occupied");
    auto restore = [&] {
        client.close();
        bool connected = false;
        pause({}, 900ms);
        for (int round = 0; round < 5 && !connected; ++round) {
            for (auto endpoint : {alternate, original}) {
                try {
                    client.open(endpoint, {}, {});
                    updated = client.info({});
                    if (!same(baseline, updated)) continue;
                    connected = true;
                    break;
                } catch (const Failure&) {}
            }
            if (!connected) pause({}, 900ms);
        }
        check(connected, "cannot locate board to restore it");
        client.applyAdc(true, baseline.range, updated.network, {});
        client.applyAdc(false, baseline.divider, updated.network, {});
        client.send(networkCommand(baseline.network), {});
        pause({}, 850ms);
        const auto boot = updated.boot;
        restartAndRead(client, original, updated);
        check(updated.network == baseline.network && updated.range == baseline.range &&
              updated.divider == baseline.divider && updated.boot != boot && same(baseline, updated),
              "original persisted settings restored and verified");
        if (initial.range != baseline.range) {
            client.send(command(0xa3e2, Bytes{initial.range, 1}), {});
        }
        if (initial.divider != baseline.divider) {
            client.send(command(0xa3d0, Bytes{static_cast<std::uint8_t>(initial.divider),
                        static_cast<std::uint8_t>(initial.divider >> 8), 1}), {});
        }
        updated = client.info({});
        check(updated.range == initial.range && updated.divider == initial.divider,
              "original running values restored");
        std::cout << "restored original port, network and ADC settings; boot count " << updated.boot << '\n';
    };
    try {
        check(client.applyAdc(true, range, baseline.network, {}).range == range, "apply hardware range");
        check(client.applyAdc(false, divider, baseline.network, {}).divider == divider, "apply hardware rate");
        auto network = baseline.network;
        network.endpoint = alternate;
        client.send(networkCommand(network), {});
        pause({}, 850ms);
        restartAndRead(client, alternate, updated);
        check(updated.network == network && updated.range == range && updated.divider == divider &&
              updated.boot != baseline.boot && same(baseline, updated), "changed port and persisted ADC settings");
        std::cout << "verified alternate port and saved range/rate after restart\n";
    } catch (...) {
        restore();
        throw;
    }
    restore();
}

void alias(Ip ip) {
    const auto candidates = adapters();
    const auto entry = std::ranges::find_if(candidates, [ip](const auto& a) { return a.binding.source == ip; });
    check(entry != candidates.end(), "test adapter unavailable");
    Binding binding{};
    {
        TemporaryAddress temporary;
        binding = temporary.acquire(*entry, {0xc0a80100, 24}, 0xc0a801fa, {});
        const auto active = adapters();
        check(std::ranges::any_of(active, [ip](const auto& a) { return a.binding.source == ip; }), "original IP changed");
    }
    const auto active = adapters();
    check(std::ranges::none_of(active, [binding](const auto& a) { return a.binding.source == binding.source; }),
          "temporary address did not clean up");
}
void crossHardware(Endpoint original, Ip target, Ip source) {
    const Endpoint moved{target, original.port};
    const Subnet factory{target & prefixMask(24), 24};
    const auto available = adapters();
    const auto adapter = std::ranges::find_if(available, [&](const Adapter& item) {
        return item.binding.source == source && (source & prefixMask(item.prefix)) ==
               (original.ip & prefixMask(item.prefix));
    });
    check(adapter != available.end(), "board LAN adapter unavailable");

    Connection client;
    client.open(original, adapter->binding, {});
    const auto before = client.info({});
    check(before.network.endpoint == original && client.echo({}), "cross-subnet baseline");
    client.close();
    TemporaryAddress lease;
    const auto binding = lease.acquire(*adapter, factory, moved.ip, {});
    check(std::ranges::any_of(adapters(), [&](const auto& row) {
        return row.binding.index == binding.index && row.binding.source == adapter->binding.source;
    }), "primary IPv4 address changed");
    check(!occupiedOnLink(moved.ip, binding, before.network.mac), "factory test IP is already occupied");
    lease.release();
    check(std::ranges::none_of(adapters(), [&](const auto& row) {
        return row.binding.index == binding.index && row.binding.source == binding.source;
    }), "temporary IPv4 address did not clean up");
    std::cout << "temporary address preflight and cleanup passed" << std::endl;
    const auto migrationBinding = lease.acquire(*adapter, factory, moved.ip, {});
    auto desired = before.network;
    desired.endpoint = moved;
    desired.gateway = factory.first();
    auto restore = [&] {
        client.close();
        pause({}, 900ms);
        bool located = false;
        for (int attempt = 0; attempt < 5 && !located; ++attempt) {
            for (auto endpoint : {moved, original}) {
                try {
                    client.open(endpoint, endpoint == moved ? migrationBinding : adapter->binding, {});
                    if (same(before, client.info({}))) {
                        located = true;
                        break;
                    }
                } catch (const Failure&) {}
            }
            if (!located) pause({}, 900ms);
        }
        check(located, "could not locate the test board for recovery");
        client.send(networkCommand(before.network), {});
        pause({}, 850ms);
        Info restored;
        restartAndRead(client, original, restored, adapter->binding);
        check(same(before, restored) && restored.network == before.network &&
              restored.divider == before.divider && restored.range == before.range,
              "original network and ADC readback after cross-subnet recovery");
        lease.release();
        std::cout << "original board settings restored; temporary IPv4 released" << std::endl;
    };
    try {
        client.open(original, adapter->binding, {});
        check(same(before, client.info({})), "board identity changed before migration");
        client.send(networkCommand(desired), {});
        pause({}, 850ms);
        Info current;
        restartAndRead(client, moved, current, migrationBinding);
        check(same(before, current) && current.network == desired && current.boot != before.boot,
              "cross-subnet reconnection and readback");
        client.close();
        pause({}, 900ms);
        // The work window acquires and releases its own address during discovery.
        lease.release();
        {
            Session session(true, [] {});
            const Subnet range{moved.ip & prefixMask(28), 28};
            session.startScan(*adapter, moved.port, {range});
            waitEvent(session, [&](const Event& e) { return e.hit && e.hit->target.endpoint == moved; }, 15s);
        }
        const auto reacquired = lease.acquire(*adapter, factory, moved.ip, {});
        check(reacquired.source == migrationBinding.source, "temporary IPv4 changed before restore");
        std::cout << "cross-subnet discovery and verified readback passed" << std::endl;
    } catch (...) {
        if (std::ranges::none_of(adapters(), [&](const auto& a) { return a.binding.source == migrationBinding.source; }))
            lease.acquire(*adapter, factory, moved.ip, {});
        restore();
        throw;
    }
    restore();
}

}

int main(int argc, char** argv) {
    try {
        Winsock winsock;
        const auto mode = argc > 1 ? std::string_view(argv[1]) : "";
        const auto argumentIp = [&](int index) {
            check(index < argc, "explicit IPv4 argument required");
            const std::string text = argv[index];
            const auto ip = parseIp(std::wstring(text.begin(), text.end()));
            check(ip && validDeviceIp(*ip), "invalid IPv4 test argument");
            return *ip;
        };
        if (mode == "--native-session") nativeSessionTests();
        else if (mode == "--shared-factory") sharedFactoryTests();
        else if (mode == "--window-switch") windowSwitchTests();
        else if (mode == "--hardware") {
            const auto port = argc > 3 ? std::stoul(argv[3]) : 6000u;
            check(port && port <= 65535, "invalid TCP port");
            hardware({argumentIp(2), static_cast<std::uint16_t>(port)});
        }
        else if (mode == "--check-update") {
            const auto result = checkUpdate();
            std::wcout << L"state=" << static_cast<int>(result.state) << L" tag=" << result.tag << L'\n';
            return result.state == UpdateState::failed ? 1 : 0;
        }
        else if (mode == "--alias") alias(argumentIp(2));
        else if (mode == "--cross-hardware")
            crossHardware({argumentIp(2), 6000}, argumentIp(3), argumentIp(4));
        else {
            codec();
            updateTests();
            restoreTests();
            stagedNetworkReadback();
            transport();
            worker();
            discoveryProgress();
            std::cout << "Codec, loopback transport, cancellation, polling and restart passed\n";
        }
    } catch (const Failure& failure) {
        const int length = WideCharToMultiByte(CP_UTF8, 0, failure.message.data(),
            static_cast<int>(failure.message.size()), nullptr, 0, nullptr, nullptr);
        std::string utf8(length, '\0');
        WideCharToMultiByte(CP_UTF8, 0, failure.message.data(),
            static_cast<int>(failure.message.size()), utf8.data(), length, nullptr, nullptr);
        std::cerr << utf8 << '\n';
        return 1;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
