#pragma once
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#include <iphlpapi.h>
#include <array>
#include <compare>
#include <chrono>
#include <cstdint>
#include <optional>
#include <span>
#include <stop_token>
#include <string>
#include <vector>

namespace e1682 {
using Ip = std::uint32_t;
using Bytes = std::vector<std::uint8_t>;
using Mac = std::array<std::uint8_t, 6>;
using Id = std::array<std::uint8_t, 4>;
using Clock = std::chrono::steady_clock;
using namespace std::chrono_literals;

struct Endpoint {
    Ip ip{};
    std::uint16_t port{};
    auto operator<=>(const Endpoint&) const = default;
};
struct Network {
    Endpoint endpoint;
    Ip gateway{};
    Ip mask{};
    Mac mac{};
    bool operator==(const Network&) const = default;
};
struct Info {
    Id id{}, hardware{}, firmware{};
    Network network;
    std::uint8_t range{};
    std::uint16_t boot{}, divider{};
};
struct Binding {
    NET_IFINDEX index{};
    Ip source{};
};
struct Adapter {
    Binding binding;
    std::wstring name;
    unsigned prefix{};
    bool physical{}, hasGateway{};
    std::wstring key;
};
struct Subnet {
    Ip base{};
    unsigned prefix{};
    Ip first() const;
    Ip last() const;
    bool contains(Ip ip) const;
};
struct Failure {
    std::wstring message;
};
struct Cancelled {};

std::optional<Ip> parseIp(const std::wstring& value);
std::optional<Mac> parseMac(const std::wstring& value);
std::optional<Subnet> parseSubnet(const std::wstring& value);
std::wstring formatIp(Ip ip);
std::wstring formatHex(std::span<const std::uint8_t> bytes, wchar_t separator = L':');
std::wstring formatEndpoint(Endpoint endpoint);
std::wstring formatRate(std::uint16_t divider);
std::optional<std::uint16_t> parseRate(const std::wstring& value);
bool validDeviceIp(Ip ip);
bool validNetwork(const Network& value, bool allowOffSubnetGateway = false);
Ip prefixMask(unsigned prefix);
std::vector<Adapter> adapters();
int adapterIndex(std::span<const Adapter> options, const std::wstring& key, Ip source);
bool specificRoute(Ip target, NET_IFINDEX index);
bool occupiedOnLink(Ip target, Binding binding, const Mac& own);
std::wstring systemError(DWORD code);
void pause(std::stop_token stop, std::chrono::milliseconds duration);

class Winsock {
public:
    Winsock();
    ~Winsock();
    Winsock(const Winsock&) = delete;
    Winsock& operator=(const Winsock&) = delete;
};

constexpr unsigned maxNativeMacs = 8;
struct MacCandidates {
    std::array<Mac, maxNativeMacs> values{};
    unsigned size{}, unverified{};
};
class NetworkService {
public:
    virtual ~NetworkService() = default;
    virtual std::wstring startupIssue() const { return {}; }
    virtual Binding acquire(const Adapter&, Subnet, Ip, unsigned& handle) = 0;
    virtual void release(unsigned handle) noexcept = 0;
    virtual void renew(unsigned handle) = 0;
    virtual MacCandidates collect(Binding, Ip, std::stop_token) = 0;
    virtual unsigned pin(Binding, Endpoint, const Mac&) = 0;
    virtual void checkPin(Binding binding, Endpoint endpoint, const Mac& mac, unsigned owned = 0) {
        if (owned) renewPin(owned);
        else releasePin(pin(binding, endpoint, mac));
    }
    virtual void renewPin(unsigned handle) = 0;
    virtual void releasePin(unsigned handle) = 0;
};

// All candidate checks share a deadline, leaving the helper time to clean up and reply.
inline constexpr auto addressDetectionBudget = 5s;
template<class Probe>
Binding selectTemporaryAddress(const Adapter& adapter, Subnet subnet, Ip excluded,
                               std::stop_token stop, Probe probe,
                               Clock::time_point deadline = Clock::now() + addressDetectionBudget) {
    unsigned attempts{};
    for (Ip ip = subnet.last(); ip && ip >= subnet.first() && attempts < 4; --ip) {
        if (stop.stop_requested()) throw Cancelled{};
        if (Clock::now() >= deadline) break;
        if (!validDeviceIp(ip) || ip == excluded || ip == adapter.binding.source) continue;
        ++attempts;
        if (probe(ip,deadline)) return {adapter.binding.index,ip};
    }
    if (stop.stop_requested()) throw Cancelled{};
    if (Clock::now() >= deadline)
        throw Failure{L"临时地址冲突检测超时 / Temporary address detection timed out"};
    throw Failure{L"临时地址候选均不可用 / No available temporary address"};
}

class TemporaryAddress {
public:
    explicit TemporaryAddress(NetworkService* service = nullptr, bool journal = false) : service_(service), journal_(journal) {}
    ~TemporaryAddress();
    TemporaryAddress(const TemporaryAddress&) = delete;
    TemporaryAddress& operator=(const TemporaryAddress&) = delete;
    Binding acquire(const Adapter& adapter, Subnet subnet, Ip excluded, std::stop_token stop);
    void renew();
    void release() noexcept;
private:
    NetworkService* service_{};
    bool journal_{};
    unsigned remote_{};
    MIB_UNICASTIPADDRESS_ROW row_{};
    bool owned_{};
    Clock::time_point nextRenewal_{};
};

Bytes command(std::uint16_t opcode, std::span<const std::uint8_t> data);
Info decodeInfo(std::span<const std::uint8_t> frame);
Bytes networkCommand(const Network& net);

class Connection {
public:
    Connection() = default;
    ~Connection();
    Connection(const Connection&) = delete;
    Connection& operator=(const Connection&) = delete;
    void open(Endpoint endpoint, Binding binding, std::stop_token stop,
              std::chrono::milliseconds timeout = 1500ms);
    // True means the nonblocking connect completed immediately.
    bool startOpen(Endpoint endpoint, Binding binding, std::stop_token stop);
    Ip localIp() const;
    void finishOpen(std::stop_token stop, std::chrono::milliseconds timeout);
    void close() noexcept;
    void send(const Bytes& frame, std::stop_token stop);
    Info info(std::stop_token stop, std::chrono::milliseconds timeout = 1500ms);
    bool echo(std::stop_token stop, std::chrono::milliseconds timeout = 800ms);
    void restart(std::stop_token stop);
    Info applyAdc(bool range, std::uint16_t value, const Network& expected, std::stop_token stop);
private:
    void ready(bool write, Clock::time_point deadline, std::stop_token stop);
    Bytes receive(std::size_t size, std::chrono::milliseconds timeout, std::stop_token stop);
    SOCKET socket_{INVALID_SOCKET};
    Clock::time_point lastSent_{};
};
}
