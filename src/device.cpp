#include "device.hpp"
#include "native.hpp"

#include <algorithm>
#include <bit>
#include <cmath>
#include <cstdio>
#include <cwchar>
#include <thread>

namespace e1682 {
namespace {
sockaddr_in address(Ip ip, std::uint16_t port = 0) {
    sockaddr_in result{};
    result.sin_family = AF_INET;
    result.sin_addr.s_addr = htonl(ip);
    result.sin_port = htons(port);
    return result;
}

void cancelled(std::stop_token stop) {
    if (stop.stop_requested()) throw Cancelled{};
}

[[noreturn]] void socketError(const wchar_t* stage, int code = WSAGetLastError()) {
    throw Failure{std::wstring(stage) + L" (" + std::to_wstring(code) + L") " + systemError(code)};
}

std::uint16_t get16(std::span<const std::uint8_t> f, std::size_t i) {
    return static_cast<std::uint16_t>(f[i] | (f[i + 1] << 8));
}

Ip getIp(std::span<const std::uint8_t> f, std::size_t i) {
    return (Ip(f[i]) << 24) | (Ip(f[i + 1]) << 16) | (Ip(f[i + 2]) << 8) | f[i + 3];
}

void appendIp(Bytes& f, Ip ip) {
    for (int shift : {24, 16, 8, 0}) f.push_back(static_cast<std::uint8_t>(ip >> shift));
}

bool validMac(const Mac& mac) {
    return !(mac[0] & 1) && std::ranges::any_of(mac, [](auto byte) { return byte != 0; });
}
}

Ip prefixMask(unsigned prefix) { return prefix == 0 ? 0 : 0xffffffffu << (32 - prefix); }
Ip Subnet::first() const { return prefix >= 31 ? base : base + 1; }
Ip Subnet::last() const { return (base | ~prefixMask(prefix)) - (prefix < 31 ? 1 : 0); }
bool Subnet::contains(Ip ip) const { return (ip & prefixMask(prefix)) == base; }

std::optional<Ip> parseIp(const std::wstring& value) {
    const auto first = value.find_first_not_of(L" \t\r\n");
    if (first == std::wstring::npos) return {};
    const auto end = value.find_last_not_of(L" \t\r\n") + 1;
    auto pos = first;
    Ip ip = 0;
    for (int octet = 0; octet < 4; ++octet) {
        if (octet && (pos >= end || value[pos++] != L'.')) return {};
        const auto start = pos;
        unsigned n = 0;
        while (pos < end && value[pos] >= L'0' && value[pos] <= L'9') {
            n = 10 * n + value[pos++] - L'0';
            if (n > 255) return {};
        }
        if (pos == start) return {};
        ip = (ip << 8) | n;
    }
    return pos == end ? std::optional<Ip>{ip} : std::nullopt;
}
std::optional<Mac> parseMac(const std::wstring& value) {
    if (value.size() != 17 || (value[2] != L':' && value[2] != L'-')) return {};
    Mac mac{};
    auto digit = [](wchar_t c) {
        if (c >= L'0' && c <= L'9') return int(c - L'0');
        if (c >= L'a' && c <= L'f') return int(c - L'a') + 10;
        if (c >= L'A' && c <= L'F') return int(c - L'A') + 10;
        return -1;
    };
    for (std::size_t i = 0; i < mac.size(); ++i) {
        int high = digit(value[i * 3]), low = digit(value[i * 3 + 1]);
        if (high < 0 || low < 0 || (i < 5 && value[i * 3 + 2] != value[2])) return {};
        mac[i] = static_cast<std::uint8_t>((high << 4) | low);
    }
    return validMac(mac) ? std::optional{mac} : std::nullopt;
}
std::optional<Subnet> parseSubnet(const std::wstring& input) {
    const auto first = input.find_first_not_of(L" \t\r\n");
    if (first == std::wstring::npos) return {};
    const auto value = input.substr(first, input.find_last_not_of(L" \t\r\n") - first + 1);
    const auto slash = value.find(L'/');
    if (slash == std::wstring::npos || value.size() != slash + 3) return {};
    auto ip = parseIp(value.substr(0, slash));
    const auto a = value[slash + 1], b = value[slash + 2];
    if (!ip || a < L'0' || a > L'9' || b < L'0' || b > L'9') return {};
    const unsigned prefix = (a - L'0') * 10 + b - L'0';
    if (prefix < 24 || prefix > 30) return {};
    return Subnet{*ip & prefixMask(prefix), prefix};
}
std::wstring formatIp(Ip ip) {
    auto a = address(ip);
    wchar_t value[16]{};
    InetNtopW(AF_INET, &a.sin_addr, value, 16);
    return value;
}
std::wstring formatHex(std::span<const std::uint8_t> bytes, wchar_t separator) {
    constexpr wchar_t hex[] = L"0123456789ABCDEF";
    std::wstring result;
    for (auto byte : bytes) {
        if (!result.empty() && separator) result.push_back(separator);
        result.push_back(hex[byte >> 4]);
        result.push_back(hex[byte & 15]);
    }
    return result;
}
std::wstring formatEndpoint(Endpoint endpoint) {
    return formatIp(endpoint.ip) + L":" + std::to_wstring(endpoint.port);
}
std::wstring formatRate(std::uint16_t divider) {
    if (!divider) return L"—";
    wchar_t text[24]{};
    std::swprintf(text, 24, L"%.6f", 130000.0 / divider);
    std::wstring output = text;
    output.erase(output.find_last_not_of(L'0') + 1);
    if (output.ends_with(L'.')) output.pop_back();
    return output;
}
std::optional<std::uint16_t> parseRate(const std::wstring& value) {
    if (value.empty() || value.find_first_not_of(L"0123456789.") != std::wstring::npos) return {};
    wchar_t* end{};
    const double rate = std::wcstod(value.c_str(), &end);
    if (*end || !std::isfinite(rate) || rate <= 0) return {};
    const double division = 130000.0 / rate;
    if (division < 649.5 || division >= 65535.5) return {};
    return static_cast<std::uint16_t>(std::lround(division));
}
bool validDeviceIp(Ip ip) {
    const auto first = ip >> 24;
    return first > 0 && first != 127 && first < 224;
}
bool validNetwork(const Network& value, bool allowOffSubnetGateway) {
    const auto ip = value.endpoint.ip;
    const auto hostMask = ~value.mask;
    if (!validDeviceIp(ip) || !value.endpoint.port || !validMac(value.mac) ||
        value.mask == 0 || (hostMask & (hostMask + 1)) != 0) return false;
    auto host = [hostMask](Ip addr) {
        const Ip bits = addr & hostMask;
        return hostMask <= 1 || (bits != 0 && bits != hostMask);
    };
    return host(ip) && (!value.gateway ||
        (validDeviceIp(value.gateway) && value.gateway != ip && host(value.gateway) &&
         (allowOffSubnetGateway || (value.gateway & value.mask) == (ip & value.mask))));
}
std::wstring systemError(DWORD code) {
    wchar_t buffer[256]{};
    auto count = FormatMessageW(FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS,
                                nullptr, code, 0, buffer, 256, nullptr);
    while (count && (buffer[count - 1] == L'\r' || buffer[count - 1] == L'\n')) --count;
    return std::wstring(buffer, count);
}
void pause(std::stop_token stop, std::chrono::milliseconds duration) {
    const auto end = Clock::now() + duration;
    while (Clock::now() < end) {
        cancelled(stop);
        std::this_thread::sleep_for(std::min(25ms,
            std::chrono::ceil<std::chrono::milliseconds>(end - Clock::now())));
    }
    cancelled(stop);
}
Winsock::Winsock() {
    WSADATA data{};
    if (const int code = WSAStartup(MAKEWORD(2, 2), &data); code)
        socketError(L"Windows 套接字初始化失败 / Winsock initialization failed", code);
}
Winsock::~Winsock() { WSACleanup(); }

std::vector<Adapter> adapters() {
    ULONG length = 15000;
    std::vector<ULONG_PTR> buffer;
    ULONG code;
    do {
        buffer.resize((length + sizeof(ULONG_PTR) - 1) / sizeof(ULONG_PTR));
        code = GetAdaptersAddresses(AF_INET, GAA_FLAG_SKIP_ANYCAST | GAA_FLAG_SKIP_MULTICAST |
                                    GAA_FLAG_SKIP_DNS_SERVER | GAA_FLAG_INCLUDE_GATEWAYS, nullptr,
                                    reinterpret_cast<PIP_ADAPTER_ADDRESSES>(buffer.data()), &length);
    } while (code == ERROR_BUFFER_OVERFLOW);
    std::vector<Adapter> all;
    if (code != NO_ERROR) return all;
    for (auto* a = reinterpret_cast<PIP_ADAPTER_ADDRESSES>(buffer.data()); a; a = a->Next) {
        if (a->OperStatus != IfOperStatusUp ||
            (a->IfType != IF_TYPE_ETHERNET_CSMACD && a->IfType != IF_TYPE_IEEE80211)) continue;
        MIB_IF_ROW2 row{};
        row.InterfaceLuid = a->Luid;
        const bool physical = GetIfEntry2(&row) == NO_ERROR && row.InterfaceAndOperStatusFlags.HardwareInterface;
        std::wstring key;
        for (const char* c = a->AdapterName; *c; ++c) key.push_back(*c);
        for (auto* u = a->FirstUnicastAddress; u; u = u->Next) {
            if (u->Address.lpSockaddr->sa_family != AF_INET || u->DadState != IpDadStatePreferred)
                continue;
            const auto ip = ntohl(reinterpret_cast<sockaddr_in*>(u->Address.lpSockaddr)->sin_addr.s_addr);
            all.push_back({{a->IfIndex, ip}, a->FriendlyName, u->OnLinkPrefixLength, physical, a->FirstGatewayAddress != nullptr, key});
        }
    }
    std::stable_sort(all.begin(), all.end(), [](const Adapter& a, const Adapter& b) {
        return std::pair{a.physical, a.hasGateway} > std::pair{b.physical, b.hasGateway};
    });
    return all;
}
int adapterIndex(std::span<const Adapter> options, const std::wstring& key, Ip source) {
    int fallback = -1;
    for (int i = 0; i < static_cast<int>(options.size()); ++i) {
        if (options[i].key != key) continue;
        if (options[i].binding.source == source) return i;
        if (fallback < 0) fallback = i;
    }
    return fallback;
}
bool specificRoute(Ip target, NET_IFINDEX index) {
    SOCKADDR_INET destination{}, source{};
    destination.Ipv4 = address(target);
    MIB_IPFORWARD_ROW2 route{};
    return GetBestRoute2(nullptr, index, nullptr, &destination, 0, &route, &source) == NO_ERROR &&
           route.DestinationPrefix.PrefixLength != 0 && route.NextHop.Ipv4.sin_addr.s_addr != 0;
}
bool occupiedOnLink(Ip target, Binding binding, const Mac& own) {
    if (!binding.index || !binding.source) return false;
    if (target == binding.source) return true;
    SOCKADDR_INET endpoint{}, source{}, selected{};
    endpoint.Ipv4 = address(target);
    source.Ipv4 = address(binding.source);
    MIB_IPFORWARD_ROW2 route{};
    if (GetBestRoute2(nullptr, binding.index, &source, &endpoint, 0, &route, &selected) != NO_ERROR ||
        route.NextHop.Ipv4.sin_addr.s_addr != 0) return false;
    ULONG length = 8;
    alignas(ULONG) std::array<std::uint8_t, 8> bytes{};
    return SendARP(endpoint.Ipv4.sin_addr.s_addr, source.Ipv4.sin_addr.s_addr,
                   bytes.data(), &length) == NO_ERROR &&
           (length != own.size() || !std::equal(own.begin(), own.end(), bytes.begin()));
}
TemporaryAddress::~TemporaryAddress() { release(); }
Binding TemporaryAddress::acquire(const Adapter& adapter, Subnet subnet, Ip excluded, std::stop_token stop) {
    release();
    cancelled(stop);
    if (service_) {
        auto binding = service_->acquire(adapter, subnet, excluded, remote_);
        nextRenewal_ = Clock::now() + 45s;
        if (stop.stop_requested()) { release(); throw Cancelled{}; }
        return binding;
    }
    for (Ip candidate = subnet.last(); candidate >= subnet.first(); --candidate) {
        cancelled(stop);
        if (!validDeviceIp(candidate) || candidate == excluded || candidate == adapter.binding.source)
            continue;
        InitializeUnicastIpAddressEntry(&row_);
        row_.InterfaceIndex = adapter.binding.index;
        row_.Address.Ipv4 = address(candidate);
        row_.OnLinkPrefixLength = static_cast<UINT8>(subnet.prefix);
        row_.PrefixOrigin = IpPrefixOriginManual;
        row_.SuffixOrigin = IpSuffixOriginManual;
        row_.SkipAsSource = TRUE;
        row_.PreferredLifetime = row_.ValidLifetime = 120;
        if (journal_) {
            if (ConvertInterfaceIndexToLuid(row_.InterfaceIndex, &row_.InterfaceLuid) != NO_ERROR)
                throw Failure{L"临时 IPv4 网卡已不可用 / Temporary IPv4 adapter unavailable"};
            auto current = row_;
            if (GetUnicastIpAddressEntry(&current) == NO_ERROR) continue;
            recordTemporaryAddress(row_);
        }
        auto error = CreateUnicastIpAddressEntry(&row_);
        if (error != NO_ERROR) {
            if (journal_) forgetTemporaryAddress(row_);
            if (error == ERROR_OBJECT_ALREADY_EXISTS) continue;
            throw Failure{L"无法添加临时地址 / Cannot add temporary address (" +
                          std::to_wstring(error) + L") " + systemError(error)};
        }
        owned_ = true;
        const auto deadline = Clock::now() + 5s;
        try {
            while (Clock::now() < deadline) {
                auto state = row_;
                if (GetUnicastIpAddressEntry(&state) != NO_ERROR) break;
                if (state.DadState == IpDadStatePreferred) {
                    nextRenewal_ = Clock::now() + 45s;
                    return {adapter.binding.index, candidate};
                }
                if (state.DadState == IpDadStateDuplicate || state.DadState == IpDadStateInvalid)
                    break;
                pause(stop, 100ms);
            }
        } catch (...) {
            release();
            throw;
        }
        release();
        if (subnet.last() - candidate >= 3) break;
    }
    throw Failure{L"临时地址冲突或检测超时 / Temporary address conflict or detection timeout"};
}
void TemporaryAddress::renew() {
    if (Clock::now() < nextRenewal_) return;
    if (remote_) {
        service_->renew(remote_);
        nextRenewal_ = Clock::now() + 45s;
        return;
    }
    if (!owned_) return;
    if (const auto code = SetUnicastIpAddressEntry(&row_); code != NO_ERROR)
        throw Failure{L"临时地址续期失败 / Temporary address renewal failed (" +
                      std::to_wstring(code) + L")"};
    nextRenewal_ = Clock::now() + 45s;
}
void TemporaryAddress::release() noexcept {
    if (remote_) { service_->release(remote_); remote_ = 0; }
    if (owned_) {
        const auto result = DeleteUnicastIpAddressEntry(&row_);
        if (journal_ && (result == NO_ERROR || result == ERROR_NOT_FOUND || result == ERROR_FILE_NOT_FOUND)) {
            try { forgetTemporaryAddress(row_); } catch (const Failure&) {}
        }
        owned_ = false;
    }
}

Bytes command(std::uint16_t opcode, std::span<const std::uint8_t> data) {
    Bytes frame{0xaa, 0x55, static_cast<std::uint8_t>(data.size() + 7),
                static_cast<std::uint8_t>(opcode), static_cast<std::uint8_t>(opcode >> 8)};
    frame.insert(frame.end(), data.begin(), data.end());
    frame.insert(frame.end(), {0x55, 0xaa});
    return frame;
}
Info decodeInfo(std::span<const std::uint8_t> frame) {
    constexpr std::array<std::uint8_t, 5> header{0xaa, 0x55, 0x2e, 0x52, 0xa4};
    if (frame.size() != 46 || !std::equal(header.begin(), header.end(), frame.begin()))
        throw Failure{L"设备回复格式错误 / Invalid device information reply"};
    Info info{};
    std::copy_n(frame.begin() + 5, 4, info.id.begin());
    std::copy_n(frame.begin() + 9, 4, info.hardware.begin());
    std::copy_n(frame.begin() + 13, 4, info.firmware.begin());
    info.network.endpoint = {getIp(frame, 17), get16(frame, 21)};
    info.network.gateway = getIp(frame, 23);
    info.network.mask = getIp(frame, 27);
    std::copy_n(frame.begin() + 31, 6, info.network.mac.begin());
    info.range = frame[37];
    info.boot = get16(frame, 38);
    info.divider = get16(frame, 40);
    return info;
}
Bytes networkCommand(const Network& value) {
    Bytes data;
    appendIp(data, value.endpoint.ip);
    data.push_back(static_cast<std::uint8_t>(value.endpoint.port));
    data.push_back(static_cast<std::uint8_t>(value.endpoint.port >> 8));
    appendIp(data, value.gateway);
    appendIp(data, value.mask);
    data.insert(data.end(), value.mac.begin(), value.mac.end());
    return command(0xa3a0, data);
}

Connection::~Connection() { close(); }
void Connection::close() noexcept {
    if (socket_ != INVALID_SOCKET) closesocket(socket_);
    socket_ = INVALID_SOCKET;
    lastSent_ = {};
}
void Connection::ready(bool writing, Clock::time_point deadline, std::stop_token stop) {
    for (;;) {
        cancelled(stop);
        if (Clock::now() >= deadline) throw Failure{L"网络操作超时 / Network operation timed out"};
        fd_set data, errors;
        FD_ZERO(&data);
        FD_ZERO(&errors);
        FD_SET(socket_, &data);
        FD_SET(socket_, &errors);
        timeval timeout{0, 25000};
        const auto result = select(0, writing ? nullptr : &data, writing ? &data : nullptr,
                                   &errors, &timeout);
        if (result == SOCKET_ERROR) socketError(L"套接字等待失败 / Socket wait failed");
        if (result > 0) return;
    }
}
void Connection::open(Endpoint endpoint, Binding binding, std::stop_token stop,
                      std::chrono::milliseconds timeout) {
    if (!startOpen(endpoint, binding, stop)) finishOpen(stop, timeout);
}
bool Connection::startOpen(Endpoint endpoint, Binding binding, std::stop_token stop) {
    cancelled(stop);
    close();
    socket_ = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (socket_ == INVALID_SOCKET) socketError(L"创建连接失败 / Cannot create socket");
    try {
        u_long nonblocking = 1;
        int enabled = 1;
        if (ioctlsocket(socket_, FIONBIO, &nonblocking) == SOCKET_ERROR ||
            setsockopt(socket_, IPPROTO_TCP, TCP_NODELAY,
                       reinterpret_cast<const char*>(&enabled), sizeof(enabled)) == SOCKET_ERROR)
            socketError(L"设置套接字失败 / Cannot configure socket");
        if (binding.index) {
            const auto outgoing = htonl(binding.index);
            if (setsockopt(socket_, IPPROTO_IP, IP_UNICAST_IF,
                           reinterpret_cast<const char*>(&outgoing), sizeof(outgoing)) == SOCKET_ERROR)
                socketError(L"选择网卡失败 / Cannot select adapter");
        }
        if (binding.source) {
            const auto local = address(binding.source);
            if (bind(socket_, reinterpret_cast<const sockaddr*>(&local), sizeof(local)) == SOCKET_ERROR)
                socketError(L"绑定源地址失败 / Cannot bind source address");
        }
        const auto target = address(endpoint.ip, endpoint.port);
        if (connect(socket_, reinterpret_cast<const sockaddr*>(&target), sizeof(target)) == 0) return true;
        const auto code = WSAGetLastError();
        if (code != WSAEWOULDBLOCK) socketError(L"连接失败 / Connection failed", code);
        return false;
    } catch (...) {
        close();
        throw;
    }
}
Ip Connection::localIp() const {
    sockaddr_in local{};
    int size = sizeof(local);
    return getsockname(socket_, reinterpret_cast<sockaddr*>(&local), &size) == 0 ? ntohl(local.sin_addr.s_addr) : 0;
}
void Connection::finishOpen(std::stop_token stop, std::chrono::milliseconds timeout) {
    try {
        ready(true, Clock::now() + timeout, stop);
        int code{};
        int size = sizeof(code);
        if (getsockopt(socket_, SOL_SOCKET, SO_ERROR, reinterpret_cast<char*>(&code), &size) == SOCKET_ERROR)
            socketError(L"读取连接结果失败 / Cannot read connection result");
        if (code) socketError(L"连接失败 / Connection failed", code);
    } catch (...) {
        close();
        throw;
    }
}
void Connection::send(const Bytes& frame, std::stop_token stop) {
    const auto earliest = lastSent_ + 100ms;
    if (Clock::now() < earliest)
        pause(stop, std::chrono::ceil<std::chrono::milliseconds>(earliest - Clock::now()));
    const auto deadline = Clock::now() + 1500ms;
    for (;;) {
        ready(true, deadline, stop);
        const int length = ::send(socket_, reinterpret_cast<const char*>(frame.data()),
                                  static_cast<int>(frame.size()), 0);
        if (length == static_cast<int>(frame.size())) {
            lastSent_ = Clock::now();
            return;
        }
        if (length == SOCKET_ERROR && WSAGetLastError() == WSAEWOULDBLOCK) continue;
        if (length == SOCKET_ERROR) socketError(L"发送失败 / Send failed");
        close();
        throw Failure{L"命令只发送了一部分，结果待确认 / Partial command, outcome unknown"};
    }
}
Bytes Connection::receive(std::size_t size, std::chrono::milliseconds timeout, std::stop_token stop) {
    const auto deadline = Clock::now() + timeout;
    Bytes buffer(size);
    std::size_t done = 0;
    while (done < size) {
        ready(false, deadline, stop);
        const auto count = recv(socket_, reinterpret_cast<char*>(buffer.data() + done),
                                static_cast<int>(size - done), 0);
        if (count == SOCKET_ERROR) {
            if (WSAGetLastError() == WSAEWOULDBLOCK) continue;
            socketError(L"读取失败 / Read failed");
        }
        if (!count) throw Failure{L"设备关闭了连接 / Device closed the connection"};
        done += count;
    }
    return buffer;
}
Info Connection::info(std::stop_token stop, std::chrono::milliseconds timeout) {
    send(command(0xa452, Bytes{0x13, 0xa4, 0xf1, 0xc5}), stop);
    return decodeInfo(receive(46, timeout, stop));
}
bool Connection::echo(std::stop_token stop, std::chrono::milliseconds timeout) {
    send(command(0xa3d1, Bytes{0x7f}), stop);
    return receive(8, timeout, stop) == Bytes{0xaa, 0x55, 0x08, 0xf5, 0xfa, 0x80, 0x55, 0xaa};
}
void Connection::restart(std::stop_token stop) {
    send(command(0xa4c0, Bytes{0x12, 0xa5, 0xf0, 0xce}), stop);
    close();
}
Info Connection::applyAdc(bool range, std::uint16_t value, const Network& expected, std::stop_token stop) {
    if ((range && value != 1 && value != 2) || (!range && value < 650))
        throw Failure{L"量程或采样率无效 / Invalid range or sample rate"};
    auto set = [&](std::uint8_t save) {
        Bytes data{static_cast<std::uint8_t>(value)};
        if (!range) data.push_back(static_cast<std::uint8_t>(value >> 8));
        data.push_back(save);
        send(command(range ? 0xa3e2 : 0xa3d0, data), stop);
    };
    // Check the two replies the protocol already needs. Do not write Flash on a mismatched first reply.
    const auto verify = [&](bool saved) {
        const auto current = info(stop);
        if (current.network.endpoint != expected.endpoint || current.network.mac != expected.mac)
            throw Failure{saved ? L"保存后 MAC 或地址不符，结果待确认 / MAC or endpoint changed after save; result unverified"
                                : L"即时回读 MAC 或地址不符，未发送保存 / MAC or endpoint changed; save not sent"};
        if ((range ? current.range : current.divider) != value)
            throw Failure{saved ? L"保存后读回不符 / Readback after save did not match"
                                : L"即时读回与请求不符 / Applied value did not match readback"};
        return current;
    };
    set(1);
    pause(stop, 100ms);
    verify(false);
    set(2);
    pause(stop, 800ms);
    return verify(true);
}
}
