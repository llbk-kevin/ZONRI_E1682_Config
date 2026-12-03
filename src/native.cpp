#include "native.hpp"

#include <evntrace.h>
#include <evntcons.h>
#include <tdh.h>
#include <algorithm>
#include <cstring>
#include <memory>

namespace e1682 {
namespace {
constexpr wchar_t recoveryKey[] = L"SOFTWARE\\E1682Config\\NativeRecovery";
constexpr GUID ndisProvider{0x2ed6006e, 0x4729, 0x4609, {0xb4,0x23,0x3e,0xe7,0xbc,0xd6,0x78,0xef}};
constexpr auto captureError = L"无法启动 ARP 抓包，可能已被占用或提供程序不可用 / Cannot start ARP capture; trace may be busy or the provider unavailable";

Ip ipAt(std::span<const std::uint8_t> data, std::size_t at) {
    return (Ip(data[at]) << 24) | (Ip(data[at + 1]) << 16) | (Ip(data[at + 2]) << 8) | data[at + 3];
}
unsigned be16(std::span<const std::uint8_t> data, std::size_t at) {
    return (unsigned(data[at]) << 8) | data[at + 1];
}
bool unicast(const Mac& mac) {
    return !(mac.front() & 1) && std::ranges::any_of(mac, [](auto byte) { return byte != 0; });
}
SOCKADDR_INET sockaddr(Ip value) {
    SOCKADDR_INET address{};
    address.Ipv4.sin_family = AF_INET;
    address.Ipv4.sin_addr.s_addr = htonl(value);
    return address;
}
std::wstring systemDirectory(bool windows = false) {
    wchar_t buffer[MAX_PATH]{};
    const auto count = windows ? GetWindowsDirectoryW(buffer, MAX_PATH) : GetSystemDirectoryW(buffer, MAX_PATH);
    if (!count || count >= MAX_PATH) throw Failure{L"找不到 Windows 系统目录 / Windows system directory unavailable"};
    return buffer;
}
class Key {
public:
    explicit Key(bool write) {
        if (write) {
            const auto err = RegCreateKeyExW(HKEY_LOCAL_MACHINE, recoveryKey, 0, nullptr,
                REG_OPTION_NON_VOLATILE, KEY_READ | KEY_WRITE | KEY_WOW64_64KEY, nullptr, &key_, nullptr);
            if (err) throw Failure{L"无法打开网络恢复记录 / Cannot open network recovery journal"};
        } else {
            const auto err = RegOpenKeyExW(HKEY_LOCAL_MACHINE, recoveryKey, 0, KEY_READ | KEY_WOW64_64KEY, &key_);
            if (err != ERROR_SUCCESS && err != ERROR_FILE_NOT_FOUND)
                throw Failure{L"无法读取网络恢复记录 / Cannot read network recovery journal"};
        }
    }
    ~Key() { if (key_) RegCloseKey(key_); }
    Key(const Key&) = delete;
    Key& operator=(const Key&) = delete;
    HKEY get() const { return key_; }
    void write(const std::wstring& name, const void* value, DWORD size) {
        if (RegSetValueExW(key_, name.c_str(), 0, REG_BINARY, static_cast<const BYTE*>(value), size) ||
            RegFlushKey(key_))
            throw Failure{L"无法保存网络恢复记录 / Cannot save network recovery journal"};
    }
    bool read(const std::wstring& name, void* value, DWORD& size) const {
        if (!key_) return false;
        const auto err = RegGetValueW(key_, nullptr, name.c_str(), RRF_RT_REG_BINARY, nullptr, value, &size);
        if (err == ERROR_FILE_NOT_FOUND) return false;
        if (err) throw Failure{L"无法读取网络恢复记录 / Cannot read network recovery journal"};
        return true;
    }
    void erase(const std::wstring& name) {
        const auto err = RegDeleteValueW(key_, name.c_str());
        if (err != ERROR_SUCCESS && err != ERROR_FILE_NOT_FOUND)
            throw Failure{L"无法删除网络恢复记录 / Cannot clear network recovery journal"};
    }
private:
    HKEY key_{};
};

class Module {
public:
    explicit Module(const wchar_t* name) : handle_(LoadLibraryExW(name, nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32)) {}
    ~Module() { if (handle_) FreeLibrary(handle_); }
    Module(const Module&) = delete;
    Module& operator=(const Module&) = delete;
    template<class F> F get(const char* name) {
        // GetProcAddress returns an untyped function pointer.
        const auto raw = handle_ ? GetProcAddress(handle_, name) : nullptr;
        F result{};
        static_assert(sizeof(result) == sizeof(raw));
        std::memcpy(&result, &raw, sizeof(result));
        return result;
    }
private:
    HMODULE handle_{};
};
struct Etw {
    Module trace{L"advapi32.dll"}, tdh{L"tdh.dll"};
    decltype(&OpenTraceW) open = trace.get<decltype(open)>("OpenTraceW");
    decltype(&ProcessTrace) process = trace.get<decltype(process)>("ProcessTrace");
    decltype(&CloseTrace) close = trace.get<decltype(close)>("CloseTrace");
    decltype(&ControlTraceW) control = trace.get<decltype(control)>("ControlTraceW");
    decltype(&QueryAllTracesW) query = trace.get<decltype(query)>("QueryAllTracesW");
    decltype(&TdhGetProperty) property = tdh.get<decltype(property)>("TdhGetProperty");

    bool available() const { return open && process && close && control && query && property; }
};
constexpr auto missingEtw = L"Windows ETW/TDH 组件不可用 / Windows ETW/TDH components unavailable";
constexpr auto traceName = L"trace";

struct TraceProperties {
    EVENT_TRACE_PROPERTIES properties{};
    wchar_t logger[1024]{}, path[1024]{};
    TraceProperties() {
        properties.Wnode.BufferSize = sizeof(*this);
        properties.LoggerNameOffset = offsetof(TraceProperties, logger);
        properties.LogFileNameOffset = offsetof(TraceProperties, path);
    }
    std::wstring_view text(ULONG offset) const {
        if (!offset || offset % alignof(wchar_t) || offset >= sizeof(*this)) return {};
        const auto* at = reinterpret_cast<const wchar_t*>(reinterpret_cast<const BYTE*>(this) + offset);
        const auto* end = at + (sizeof(*this) - offset) / sizeof(wchar_t);
        return {at, static_cast<std::size_t>(std::find(at, end, L'\0') - at)};
    }
};

std::vector<TraceProperties> activeTraces(Etw& etw) {
    if (!etw.query) throw Failure{missingEtw};
    std::vector<TraceProperties> rows(128);
    std::array<EVENT_TRACE_PROPERTIES*, 128> entries{};
    for (std::size_t n = 0; n < entries.size(); ++n) entries[n] = &rows[n].properties;
    ULONG count{};
    const auto result = etw.query(entries.data(), static_cast<ULONG>(entries.size()), &count);
    if (result != ERROR_SUCCESS)
        throw Failure{L"无法核对当前 ETW 会话 / Cannot check active ETW sessions"};
    rows.resize(std::min<std::size_t>(count, entries.size()));
    return rows;
}
std::optional<TRACEHANDLE> traceOwner(Etw& etw, const std::wstring& path) {
    for (const auto& row : activeTraces(etw)) {
        const auto file = row.text(row.properties.LogFileNameOffset);
        if (static_cast<int>(file.size()) == static_cast<int>(path.size()) &&
            CompareStringOrdinal(file.data(), static_cast<int>(file.size()), path.c_str(),
                                 static_cast<int>(path.size()), TRUE) == CSTR_EQUAL)
            return row.properties.Wnode.HistoricalContext;
    }
    return {};
}
void stopTrace(Etw& etw, const std::wstring& path) {
    if (const auto owned = traceOwner(etw, path)) {
        TraceProperties data;
        // Stop this exact ETW handle. A global netsh stop could stop another tool's session.
        if (!etw.control) throw Failure{missingEtw};
        const auto result = etw.control(*owned, nullptr, &data.properties, EVENT_TRACE_CONTROL_STOP);
        if (result != ERROR_SUCCESS && result != ERROR_WMI_INSTANCE_NOT_FOUND)
            throw Failure{L"无法停止本工具的 ARP 抓包 / Cannot stop this tool's ARP trace"};
    }
    if (traceOwner(etw, path)) throw Failure{L"ARP 抓包停止未确认 / ARP trace stop could not be verified"};
}
std::wstring capturePrefix() { return systemDirectory(true) + L"\\Temp\\E16"; }
void removeTraceFile(const std::wstring& path) {
    if (!DeleteFileW(path.c_str()) && GetLastError() != ERROR_FILE_NOT_FOUND)
        throw Failure{L"无法删除 ARP 抓包文件 / Cannot remove ARP capture file"};
}
class TraceFile {
public:
    explicit TraceFile(Etw& etw) : etw_(etw) {
        wchar_t temp[MAX_PATH]{};
        if (!GetTempFileNameW((systemDirectory(true) + L"\\Temp").c_str(), L"E16", 0, temp))
            throw Failure{L"无法创建 ARP 抓包文件 / Cannot create ARP capture file"};
        path_ = temp;
        try {
            Key key(true);
            DWORD size{};
            if (key.read(traceName, nullptr, size)) throw Failure{L"存在待恢复的抓包 / A trace requires recovery"};
            key.write(traceName, path_.c_str(), static_cast<DWORD>((path_.size() + 1) * sizeof(wchar_t)));
        } catch (...) {
            DeleteFileW(path_.c_str());
            throw;
        }
    }
    ~TraceFile() { if (!path_.empty()) { try { close(); } catch (...) {} } }
    const std::wstring& path() const { return path_; }
    void close() {
        if (path_.empty()) return;
        stopTrace(etw_, path_);
        removeTraceFile(path_);
        Key(true).erase(traceName);
        path_.clear();
    }
private:
    Etw& etw_;
    std::wstring path_;
};

bool startTrace(Etw& etw, const std::wstring& path, const GUID& guid, std::stop_token stop) {
    wchar_t adapter[40]{};
    std::swprintf(adapter, std::size(adapter), L"{%08lX-%04X-%04X-%02X%02X-%02X%02X%02X%02X%02X%02X}",
        guid.Data1, guid.Data2, guid.Data3, guid.Data4[0], guid.Data4[1],
        guid.Data4[2], guid.Data4[3], guid.Data4[4], guid.Data4[5], guid.Data4[6], guid.Data4[7]);
    const auto netsh = systemDirectory() + L"\\netsh.exe";
    if (GetFileAttributesW(netsh.c_str()) == INVALID_FILE_ATTRIBUTES)
        throw Failure{L"系统 netsh 不可用 / System netsh unavailable"};
    auto command = L"\"" + netsh + L"\" trace start capture=yes report=disabled persistent=no correlation=disabled "
        L"maxsize=2 filemode=circular overwrite=yes tracefile=\"" + path +
        L"\" CaptureInterface=" + adapter + L" Ethernet.Type=0x0806 PacketTruncateBytes=128";
    STARTUPINFOW startup{};
    startup.cb = sizeof(startup);
    PROCESS_INFORMATION child{};
    HANDLE job = CreateJobObjectW(nullptr, nullptr);
    if (!job) throw Failure{captureError};
    JOBOBJECT_EXTENDED_LIMIT_INFORMATION limits{};
    limits.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
    if (!SetInformationJobObject(job, JobObjectExtendedLimitInformation, &limits, sizeof(limits)) ||
        !CreateProcessW(netsh.c_str(), command.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW | CREATE_SUSPENDED,
                        nullptr, nullptr, &startup, &child)) {
        CloseHandle(job);
        throw Failure{captureError};
    }
    if (!AssignProcessToJobObject(job, child.hProcess) || ResumeThread(child.hThread) == DWORD(-1)) {
        TerminateProcess(child.hProcess, 1);
        CloseHandle(child.hThread);
        CloseHandle(child.hProcess);
        CloseHandle(job);
        throw Failure{captureError};
    }
    CloseHandle(child.hThread);
    const auto until = Clock::now() + 7s;
    DWORD exitCode = ~0u;
    while (WaitForSingleObject(child.hProcess, 25) == WAIT_TIMEOUT) {
        if (stop.stop_requested() || Clock::now() >= until) {
            TerminateProcess(child.hProcess, 1);
            WaitForSingleObject(child.hProcess, 1000);
            break;
        }
    }
    GetExitCodeProcess(child.hProcess, &exitCode);
    CloseHandle(child.hProcess);
    if (exitCode == 0) {
        // A successful netsh invocation can leave tracing helpers running on older Windows.
        limits.BasicLimitInformation.LimitFlags = 0;
        if (!SetInformationJobObject(job, JobObjectExtendedLimitInformation, &limits, sizeof(limits))) exitCode = ~0u;
    }
    CloseHandle(job);
    return exitCode == 0 && traceOwner(etw, path).has_value();
}

struct ArpEvents {
    Etw* etw{};
    Binding binding{};
    Ip target{};
    Mac local{};
    std::stop_token stop;
    std::vector<Ip> localAddresses;
    std::array<Mac, 128> candidates{};
    unsigned count{}, undecodable{};

    static void WINAPI consume(PEVENT_RECORD event) {
        auto& input = *static_cast<ArpEvents*>(event->UserContext);
        const auto& header = event->EventHeader;
        if (input.stop.stop_requested() || !IsEqualGUID(header.ProviderId, ndisProvider) ||
            header.EventDescriptor.Id != 1001 || (header.EventDescriptor.Keyword & 0xc0000000) != 0xc0000000)
            return;
        const auto get = [&](const wchar_t* name, ULONG size, void* value) {
            PROPERTY_DATA_DESCRIPTOR field{reinterpret_cast<ULONGLONG>(name), ULONG_MAX, 0};
            return input.etw->property(event, 0, nullptr, 1, &field, size, static_cast<PBYTE>(value)) == ERROR_SUCCESS;
        };
        ULONG index{}, size{};
        std::array<std::uint8_t, 128> frame{};
        if (!get(L"MiniportIfIndex", sizeof(index), &index) ||
            !get(L"FragmentSize", sizeof(size), &size) || size > frame.size() || size == 0 ||
            !get(L"Fragment", size, frame.data())) {
            ++input.undecodable;
            return;
        }
        if (input.binding.index != index) return;
        const auto link = header.EventDescriptor.Keyword & 0x10000 ? LinkFrame::wlan : LinkFrame::ethernet;
        std::optional<Mac> mac;
        for (const auto source : input.localAddresses) {
            mac = arpReply(std::span(frame).first(size), link, input.target, source, input.local);
            if (mac) break;
        }
        const auto seen = std::span(input.candidates).first(input.count);
        if (mac && input.count < input.candidates.size() && std::ranges::find(seen, *mac) == seen.end())
            input.candidates[input.count++] = *mac;
    }
};

MIB_IPNET_ROW2 rowFor(NET_IFINDEX index, Ip target) {
    MIB_IPNET_ROW2 row{};
    row.Address = sockaddr(target);
    row.InterfaceIndex = index;
    if (ConvertInterfaceIndexToLuid(index, &row.InterfaceLuid) != NO_ERROR)
        throw Failure{L"所选网卡已不可用 / Selected adapter is no longer available"};
    return row;
}
bool noEntry(DWORD error) {
    return error == ERROR_NOT_FOUND || error == ERROR_FILE_NOT_FOUND;
}
std::wstring recordFor(NET_IFINDEX index, Ip target) {
    return L"neighbor-" + std::to_wstring(index) + L"-" + formatIp(target);
}
void deleteOwned(const MIB_IPNET_ROW2& expected) {
    auto current = expected;
    const auto found = GetIpNetEntry2(&current);
    if (noEntry(found)) return;
    if (found) throw Failure{L"无法核对临时邻居映射 / Cannot verify temporary neighbor mapping"};
    if (current.State != NlnsPermanent || current.InterfaceLuid.Value != expected.InterfaceLuid.Value ||
        current.PhysicalAddressLength != expected.PhysicalAddressLength ||
        !std::equal(current.PhysicalAddress, current.PhysicalAddress + current.PhysicalAddressLength, expected.PhysicalAddress))
        return; // The current entry belongs to another owner.
    const auto result = DeleteIpNetEntry2(&current);
    if (result && !noEntry(result))
        throw Failure{L"无法清理临时邻居映射 / Cannot clear temporary neighbor mapping"};
}
bool protectedAddress(Ip target) {
    const auto addressIs = [target](const SOCKET_ADDRESS& value) {
        return value.lpSockaddr && value.lpSockaddr->sa_family == AF_INET &&
            ntohl(reinterpret_cast<const sockaddr_in*>(value.lpSockaddr)->sin_addr.s_addr) == target;
    };
    ULONG size = 16000;
    std::vector<ULONG_PTR> memory;
    ULONG result;
    auto* entries = static_cast<IP_ADAPTER_ADDRESSES*>(nullptr);
    do {
        memory.resize((size + sizeof(ULONG_PTR) - 1) / sizeof(ULONG_PTR));
        entries = reinterpret_cast<IP_ADAPTER_ADDRESSES*>(memory.data());
        result = GetAdaptersAddresses(AF_INET, GAA_FLAG_INCLUDE_GATEWAYS, nullptr, entries, &size);
    } while (result == ERROR_BUFFER_OVERFLOW);
    if (result != NO_ERROR) return true;
    for (const auto* entry = entries; entry; entry = entry->Next) {
        for (auto* row = entry->FirstUnicastAddress; row; row = row->Next) if (addressIs(row->Address)) return true;
        for (auto* row = entry->FirstGatewayAddress; row; row = row->Next) if (addressIs(row->Address)) return true;
        for (auto* row = entry->FirstDnsServerAddress; row; row = row->Next) if (addressIs(row->Address)) return true;
    }
    return false;
}
std::optional<std::vector<MIB_TCPROW_OWNER_PID>> activeTcp() {
    ULONG size = 0;
    if (GetExtendedTcpTable(nullptr, &size, FALSE, AF_INET, TCP_TABLE_OWNER_PID_ALL, 0) != ERROR_INSUFFICIENT_BUFFER)
        return {};
    std::vector<ULONG_PTR> data;
    DWORD result;
    auto* table = static_cast<MIB_TCPTABLE_OWNER_PID*>(nullptr);
    do {
        data.resize((size + sizeof(ULONG_PTR) - 1) / sizeof(ULONG_PTR));
        table = reinterpret_cast<MIB_TCPTABLE_OWNER_PID*>(data.data());
        result = GetExtendedTcpTable(table, &size, FALSE, AF_INET, TCP_TABLE_OWNER_PID_ALL, 0);
    } while (result == ERROR_INSUFFICIENT_BUFFER);
    if (result != NO_ERROR) return {};
    return std::vector(table->table, table->table + table->dwNumEntries);
}
bool activeState(DWORD state) {
    return state == MIB_TCP_STATE_SYN_SENT || state == MIB_TCP_STATE_SYN_RCVD ||
           state == MIB_TCP_STATE_ESTAB || state == MIB_TCP_STATE_CLOSE_WAIT;
}
bool externalConnection(Ip target, DWORD owner) {
    const auto rows = activeTcp();
    return !rows || std::ranges::any_of(*rows, [&](const auto& row) {
        return row.dwOwningPid != owner && ntohl(row.dwRemoteAddr) == target && activeState(row.dwState);
    });
}
}

std::optional<Mac> arpReply(std::span<const std::uint8_t> frame, LinkFrame link,
                            Ip target, Ip source, const Mac& local) {
    std::size_t payload{}, sender{}, recipient{};
    if (link == LinkFrame::ethernet) {
        if (frame.size() < 14) return {};
        sender = 6;
        recipient = 0;
        payload = 14;
        auto type = be16(frame, 12);
        for (int tag = 0; tag < 2 && (type == 0x8100 || type == 0x88a8); ++tag) {
            if (frame.size() < payload + 4) return {};
            type = be16(frame, payload + 2);
            payload += 4;
        }
        if (type != 0x0806) return {};
    } else {
        if (frame.size() < 24 || (frame[0] & 0x0f) != 0x08 ||
            (frame[0] & 0x40) || (frame[1] & 0x04) || (frame[22] & 0x0f)) return {};
        const auto ds = frame[1] & 3;
        constexpr std::size_t sources[]{10, 10, 16, 24};
        constexpr std::size_t recipients[]{4, 16, 4, 16};
        sender = sources[ds];
        recipient = recipients[ds];
        payload = ds == 3 ? 30 : 24;
        if (frame[0] & 0x80) {
            if (frame.size() < payload + 2 || (frame[payload] & 0x80)) return {}; // A-MSDU
            payload += 2;
            if (frame[1] & 0x80) payload += 4;
        }
        constexpr std::uint8_t snap[]{0xaa,0xaa,0x03,0,0,0,0x08,0x06};
        if (frame.size() < payload + std::size(snap) ||
            !std::equal(std::begin(snap), std::end(snap), frame.begin() + payload)) return {};
        payload += std::size(snap);
    }
    if (frame.size() < payload + 28) return {};
    const auto arp = frame.subspan(payload);
    if (be16(arp, 0) != 1 || be16(arp, 2) != 0x0800 || arp[4] != 6 || arp[5] != 4 ||
        be16(arp, 6) != 2 || ipAt(arp, 14) != target || ipAt(arp, 24) != source ||
        !std::equal(local.begin(), local.end(), arp.begin() + 18) ||
        !std::equal(local.begin(), local.end(), frame.begin() + recipient)) return {};
    Mac mac{};
    std::copy_n(arp.begin() + 8, mac.size(), mac.begin());
    if (!unicast(mac) || mac == local || !std::equal(mac.begin(), mac.end(), frame.begin() + sender)) return {};
    return mac;
}

void NativeCapture::recover() {
    Key key(false);
    wchar_t path[MAX_PATH]{};
    DWORD size = sizeof(path);
    if (!key.read(traceName, path, size)) return;
    const auto prefix = capturePrefix();
    const std::wstring value(path, std::find(std::begin(path), std::end(path), L'\0'));
    if (size % sizeof(wchar_t) || !value.starts_with(prefix) || !value.ends_with(L".tmp") ||
        value.find_first_not_of(L"0123456789abcdefABCDEF", prefix.size()) != value.size() - 4)
        throw Failure{L"ARP 抓包恢复记录无效 / Invalid ARP trace recovery record"};
    Etw etw;
    stopTrace(etw, value);
    removeTraceFile(value);
    Key(true).erase(traceName);
}
MacCandidates NativeCapture::scan(Binding binding, Ip target, std::stop_token stop, DWORD owner) {
    Etw etw;
    if (!etw.available()) throw Failure{missingEtw};
    if (std::ranges::any_of(activeTraces(etw), [](const auto& row) {
            const auto name = row.text(row.properties.LoggerNameOffset);
            return name.starts_with(L"-NetTrace-") || name == L"NetTrace";
        }))
        throw Failure{L"ARP 抓包被其他工具占用 / ARP capture is already in use"};
    NET_LUID luid{};
    GUID guid{};
    MIB_IF_ROW2 row{};
    if (ConvertInterfaceIndexToLuid(binding.index, &luid) != NO_ERROR ||
        ConvertInterfaceLuidToGuid(&luid, &guid) != NO_ERROR)
        throw Failure{L"无法定位网卡 / Could not identify capture adapter"};
    row.InterfaceLuid = luid;
    if (GetIfEntry2(&row) != NO_ERROR || row.PhysicalAddressLength != 6)
        throw Failure{L"网卡不支持 ARP 抓包 / Selected adapter cannot perform ARP capture"};
    ArpEvents input{&etw, binding, target, {}, stop, {binding.source}};
    // With a SkipAsSource alias Windows can transmit ARP from the original IPv4.
    for (const auto& adapter : adapters())
        if (adapter.binding.index == binding.index && adapter.binding.source != binding.source)
            input.localAddresses.push_back(adapter.binding.source);
    std::copy_n(row.PhysicalAddress, input.local.size(), input.local.begin());
    TraceFile file(etw);
    try {
        pause(stop, 0ms);
        if (!startTrace(etw, file.path(), guid, stop)) {
            pause(stop, 0ms);
            throw Failure{captureError};
        }
        pause(stop, 250ms);
        const auto source = sockaddr(binding.source);
        for (int n = 0; n < 3; ++n) {
            NeighborPin::check(binding, target, owner);
            auto remote = rowFor(binding.index, target);
            // Discard only the target's dynamic entry so each probe needs a fresh ARP response.
            auto cached = remote;
            const auto found = GetIpNetEntry2(&cached);
            if (found == NO_ERROR) {
                if (cached.State == NlnsPermanent)
                    throw Failure{L"目标出现静态邻居映射 / Target gained a static neighbor entry"};
                const auto removed = DeleteIpNetEntry2(&cached);
                if (removed && !noEntry(removed))
                    throw Failure{L"无法重新解析目标邻居 / Cannot refresh target neighbor resolution"};
            }
            ResolveIpNetEntry2(&remote, &source);
            pause(stop, 300ms);
        }
        pause(stop, 350ms);
        stopTrace(etw, file.path());
        std::wstring path = file.path();
        EVENT_TRACE_LOGFILEW stream{};
        stream.LogFileName = path.data();
        stream.ProcessTraceMode = PROCESS_TRACE_MODE_EVENT_RECORD;
        stream.EventRecordCallback = &ArpEvents::consume;
        stream.Context = &input;
        auto handle = etw.open(&stream);
        if (handle == INVALID_PROCESSTRACE_HANDLE)
            throw Failure{L"无法读取 ARP 抓包 / Cannot read ARP capture"};
        const auto result = etw.process(&handle, 1, nullptr, nullptr);
        etw.close(handle);
        pause(stop, 0ms);
        if (result != ERROR_SUCCESS || (!input.count && input.undecodable))
            throw Failure{L"无法解析 NDIS 抓包 / Cannot decode NDIS capture"};
        MacCandidates candidates;
        candidates.size = std::min(input.count, maxNativeMacs);
        candidates.unverified = input.count - candidates.size;
        std::copy_n(input.candidates.begin(), candidates.size, candidates.values.begin());
        file.close();
        return candidates;
    } catch (...) {
        file.close();
        throw;
    }
}

void NeighborPin::check(Binding binding, Ip target, DWORD owner, bool owned) {
    if (!binding.index || !binding.source || !validDeviceIp(target) ||
        protectedAddress(target) || externalConnection(target, owner))
        throw Failure{L"目标是系统地址或正被其他程序使用 / Target is a system address or in use by another application"};
    MIB_UNICASTIPADDRESS_ROW local{};
    local.InterfaceIndex = binding.index;
    local.Address = sockaddr(binding.source);
    MIB_IPFORWARD_ROW2 route{};
    SOCKADDR_INET selected{};
    const auto remote = sockaddr(target);
    if (GetUnicastIpAddressEntry(&local) != NO_ERROR || local.DadState != IpDadStatePreferred ||
        GetBestRoute2(nullptr, binding.index, &local.Address, &remote, 0, &route, &selected) != NO_ERROR ||
        route.InterfaceIndex != binding.index || route.NextHop.si_family != AF_INET ||
        route.NextHop.Ipv4.sin_addr.s_addr != 0)
        throw Failure{L"目标与所选源地址不在同一二层网络 / Target is not on-link for the selected source"};
    auto saved = rowFor(binding.index, target);
    const auto found = GetIpNetEntry2(&saved);
    if (found == NO_ERROR && saved.State == NlnsPermanent && !owned)
        throw Failure{L"目标已有静态邻居映射 / Target already has a static neighbor entry"};
    if (found && !noEntry(found))
        throw Failure{L"无法检查目标邻居映射 / Cannot inspect target neighbor entry"};
}

NeighborPin::NeighborPin(Binding binding, Ip target, const Mac& mac, DWORD owner)
    : row_(rowFor(binding.index, target)), record_(recordFor(binding.index, target)) {
    check(binding, target, owner);
    if (!unicast(mac) || recoveryPending(binding.index, target))
        throw Failure{L"临时邻居映射待恢复或 MAC 无效 / Neighbor recovery pending or MAC is invalid"};
    row_.State = NlnsPermanent;
    row_.PhysicalAddressLength = static_cast<ULONG>(mac.size());
    std::copy(mac.begin(), mac.end(), row_.PhysicalAddress);
    Key key(true);
    key.write(record_, &row_, sizeof(row_));
    auto current = row_;
    const auto found = GetIpNetEntry2(&current);
    const bool dynamic = found == NO_ERROR && current.State != NlnsPermanent;
    // Replace only a dynamic row. Create checks for races with another owner.
    if (dynamic) {
        const auto removed = DeleteIpNetEntry2(&current);
        if (removed && !noEntry(removed)) {
            key.erase(record_);
            throw Failure{L"无法替换动态邻居映射 / Cannot replace dynamic neighbor entry"};
        }
    }
    const auto result = CreateIpNetEntry2(&row_);
    if (result != NO_ERROR) {
        key.erase(record_);
        throw Failure{L"无法创建临时邻居映射 / Cannot create temporary neighbor mapping"};
    }
    owned_ = true;
}
NeighborPin::~NeighborPin() { try { release(); } catch (...) {} }
void NeighborPin::verify() const {
    auto current = row_;
    if (!owned_ || GetIpNetEntry2(&current) != NO_ERROR || current.State != NlnsPermanent ||
        current.PhysicalAddressLength != row_.PhysicalAddressLength ||
        !std::equal(current.PhysicalAddress, current.PhysicalAddress + current.PhysicalAddressLength, row_.PhysicalAddress))
        throw Failure{L"临时邻居映射已变更 / Temporary neighbor mapping changed"};
}
void NeighborPin::release() {
    if (owned_) {
        deleteOwned(row_);
        Key(true).erase(record_);
        owned_ = false;
    }
}
bool NeighborPin::recoveryPending(NET_IFINDEX index, Ip target) {
    Key key(false);
    DWORD size{};
    return key.read(recordFor(index, target), nullptr, size);
}
void NeighborPin::recover() {
    Key key(true);
    for (DWORD index = 0;;) {
        wchar_t name[80]{};
        DWORD length = static_cast<DWORD>(std::size(name));
        const auto found = RegEnumValueW(key.get(), index, name, &length, nullptr, nullptr, nullptr, nullptr);
        if (found == ERROR_NO_MORE_ITEMS) break;
        if (found != ERROR_SUCCESS) throw Failure{L"无法枚举网络恢复记录 / Cannot enumerate network recovery journal"};
        if (!std::wstring_view(name).starts_with(L"neighbor-")) { ++index; continue; }
        MIB_IPNET_ROW2 entry{};
        DWORD size = sizeof(entry);
        if (!key.read(name, &entry, size) || size != sizeof(entry) || entry.Address.si_family != AF_INET ||
            entry.State != NlnsPermanent || entry.PhysicalAddressLength != 6 || !entry.InterfaceLuid.Value ||
            recordFor(entry.InterfaceIndex, ntohl(entry.Address.Ipv4.sin_addr.s_addr)) != name)
            throw Failure{L"临时邻居映射恢复记录无效 / Invalid neighbor recovery record"};
        deleteOwned(entry);
        key.erase(name);
    }
}

namespace {
std::wstring addressRecord(const MIB_UNICASTIPADDRESS_ROW& row) {
    return L"address-" + std::to_wstring(row.InterfaceIndex) + L"-" + formatIp(ntohl(row.Address.Ipv4.sin_addr.s_addr));
}
}
void recordTemporaryAddress(const MIB_UNICASTIPADDRESS_ROW& row) {
    Key key(true);
    const auto name = addressRecord(row);
    DWORD size{};
    if (key.read(name, nullptr, size))
        throw Failure{L"临时 IPv4 恢复待处理 / Temporary IPv4 recovery pending"};
    key.write(name, &row, sizeof(row));
}
void forgetTemporaryAddress(const MIB_UNICASTIPADDRESS_ROW& row) {
    Key(true).erase(addressRecord(row));
}
void recoverTemporaryAddresses() {
    Key key(true);
    for (DWORD index = 0;;) {
        wchar_t name[80]{};
        DWORD length = static_cast<DWORD>(std::size(name));
        const auto found = RegEnumValueW(key.get(), index, name, &length, nullptr, nullptr, nullptr, nullptr);
        if (found == ERROR_NO_MORE_ITEMS) break;
        if (found != ERROR_SUCCESS) throw Failure{L"无法枚举 IPv4 恢复记录 / Cannot enumerate IPv4 recovery journal"};
        if (!std::wstring_view(name).starts_with(L"address-")) { ++index; continue; }
        MIB_UNICASTIPADDRESS_ROW entry{};
        DWORD size = sizeof(entry);
        if (!key.read(name, &entry, size) || size != sizeof(entry) || entry.Address.si_family != AF_INET ||
            !entry.InterfaceLuid.Value || addressRecord(entry) != name)
            throw Failure{L"临时 IPv4 恢复记录无效 / Invalid temporary IPv4 recovery record"};
        auto current = entry;
        const auto status = GetUnicastIpAddressEntry(&current);
        if (status != NO_ERROR && !noEntry(status))
            throw Failure{L"无法核对临时 IPv4 / Cannot verify temporary IPv4 address"};
        if (status == NO_ERROR && current.InterfaceLuid.Value == entry.InterfaceLuid.Value &&
            current.OnLinkPrefixLength == entry.OnLinkPrefixLength &&
            current.PrefixOrigin == IpPrefixOriginManual && current.SuffixOrigin == IpSuffixOriginManual &&
            current.SkipAsSource && current.ValidLifetime <= 120) {
            const auto result = DeleteUnicastIpAddressEntry(&current);
            if (result && !noEntry(result))
                throw Failure{L"无法清理临时 IPv4 / Cannot clear temporary IPv4 address"};
        }
        key.erase(name);
    }
}

void abortOwnedTcp(DWORD owner, Binding binding, Endpoint endpoint) {
    const auto rows = activeTcp();
    if (!rows)
        throw Failure{L"无法核对到期的 TCP 连接 / Cannot verify expired TCP connection"};
    for (const auto& row : *rows) {
        if (row.dwOwningPid != owner || ntohl(row.dwLocalAddr) != binding.source ||
            ntohl(row.dwRemoteAddr) != endpoint.ip || ntohs(static_cast<u_short>(row.dwRemotePort)) != endpoint.port ||
            !activeState(row.dwState))
            continue;
        MIB_TCPROW close{MIB_TCP_STATE_DELETE_TCB, row.dwLocalAddr, row.dwLocalPort,
                         row.dwRemoteAddr, row.dwRemotePort};
        const auto result = SetTcpEntry(&close);
        if (result != NO_ERROR && result != ERROR_NOT_FOUND)
            throw Failure{L"无法结束到期的 TCP 连接 / Cannot abort expired TCP connection"};
    }
}
}
