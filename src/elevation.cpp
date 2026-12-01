#include "elevation.hpp"
#include <shellapi.h>
#include <algorithm>
#include <cwchar>
#include <memory>

namespace e1682 {
namespace {
enum class Operation : DWORD { acquire, renew, release };
std::wstring pipeName(DWORD pid) {
    return L"\\\\.\\pipe\\E1682Config-IPv4-" + std::to_wstring(pid);
}
bool sameExecutable(DWORD pid) {
    HANDLE process = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    if (!process) return false;
    wchar_t other[32768]{}, self[32768]{};
    DWORD size = static_cast<DWORD>(std::size(other));
    const bool ok = QueryFullProcessImageNameW(process, 0, other, &size) &&
        GetModuleFileNameW(nullptr, self, static_cast<DWORD>(std::size(self))) &&
        CompareStringOrdinal(self, -1, other, -1, TRUE) == CSTR_EQUAL;
    CloseHandle(process);
    return ok;
}
template<class T> bool transfer(HANDLE pipe, T& data, bool writing) {
    DWORD count{};
    return (writing ? WriteFile(pipe, &data, sizeof(data), &count, nullptr) :
                      ReadFile(pipe, &data, sizeof(data), &count, nullptr)) && count == sizeof(data);
}
}
struct ElevatedAddresses::Request {
    Operation operation{};
    unsigned slot{};
    Binding adapter{};
    Subnet subnet{};
    Ip excluded{};
};
struct ElevatedAddresses::Reply {
    unsigned slot{};
    Binding binding{};
    wchar_t error[256]{};
};
bool isElevated() {
    HANDLE token{};
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &token)) return false;
    TOKEN_ELEVATION elevation{};
    DWORD size{};
    const bool result = GetTokenInformation(token, TokenElevation, &elevation, sizeof(elevation), &size)
                        && elevation.TokenIsElevated;
    CloseHandle(token);
    return result;
}
bool ElevatedAddresses::request() {
    const DWORD pid = GetCurrentProcessId();
    const auto name = pipeName(pid);
    pipe_ = CreateNamedPipeW(name.c_str(), PIPE_ACCESS_DUPLEX | FILE_FLAG_FIRST_PIPE_INSTANCE,
        PIPE_TYPE_MESSAGE | PIPE_READMODE_MESSAGE | PIPE_NOWAIT | PIPE_REJECT_REMOTE_CLIENTS,
        1, sizeof(Reply), sizeof(Request), 0, nullptr);
    if (pipe_ == INVALID_HANDLE_VALUE) return false;
    wchar_t file[32768]{};
    if (!GetModuleFileNameW(nullptr, file, static_cast<DWORD>(std::size(file)))) return false;
    const auto args = L"--address-helper " + std::to_wstring(pid);
    SHELLEXECUTEINFOW info{};
    info.cbSize = sizeof(info);
    info.fMask = SEE_MASK_NOCLOSEPROCESS | SEE_MASK_NOASYNC | SEE_MASK_FLAG_NO_UI;
    info.lpVerb = L"runas";
    info.lpFile = file;
    info.lpParameters = args.c_str();
    info.nShow = SW_HIDE;
    if (!ShellExecuteExW(&info)) return false;
    const DWORD child = GetProcessId(info.hProcess);
    bool connected = false;
    const auto deadline = Clock::now() + 5s;
    while (Clock::now() < deadline && WaitForSingleObject(info.hProcess, 20) == WAIT_TIMEOUT) {
        if (!ConnectNamedPipe(pipe_, nullptr) && GetLastError() != ERROR_PIPE_CONNECTED) continue;
        ULONG client{};
        if (GetNamedPipeClientProcessId(pipe_, &client) && client == child) {
            DWORD mode = PIPE_READMODE_MESSAGE | PIPE_WAIT;
            connected = SetNamedPipeHandleState(pipe_, &mode, nullptr, nullptr) != FALSE;
            break;
        }
        DisconnectNamedPipe(pipe_);
    }
    CloseHandle(info.hProcess);
    return connected;
}
ElevatedAddresses::~ElevatedAddresses() {
    if (pipe_ != INVALID_HANDLE_VALUE) CloseHandle(pipe_);
}
ElevatedAddresses::Reply ElevatedAddresses::exchange(const Request& request) {
    std::lock_guard lock(mutex_);
    auto message = request;
    Reply reply{};
    if (!transfer(pipe_, message, true) || !transfer(pipe_, reply, false))
        throw Failure{L"临时地址服务已断开 / Temporary address service disconnected"};
    if (*reply.error) throw Failure{reply.error};
    return reply;
}
Binding ElevatedAddresses::acquire(const Adapter& adapter, Subnet subnet, Ip excluded, unsigned& handle) {
    auto reply = exchange({Operation::acquire, 0, adapter.binding, subnet, excluded});
    handle = reply.slot;
    return reply.binding;
}
void ElevatedAddresses::renew(unsigned handle) { exchange({Operation::renew, handle}); }
void ElevatedAddresses::release(unsigned handle) noexcept {
    try { exchange({Operation::release, handle}); } catch (...) {}
}
int serveAddressRequests(DWORD parent) {
    if (!isElevated()) return 1;
    HANDLE pipe = CreateFileW(pipeName(parent).c_str(), GENERIC_READ | GENERIC_WRITE, 0, nullptr,
        OPEN_EXISTING, SECURITY_SQOS_PRESENT | SECURITY_IDENTIFICATION, nullptr);
    if (pipe == INVALID_HANDLE_VALUE) return 1;
    ULONG server{};
    if (!GetNamedPipeServerProcessId(pipe, &server) || server != parent || !sameExecutable(parent)) {
        CloseHandle(pipe);
        return 1;
    }
    // Handles address leases only. Each slot can modify only an address created by this helper.
    std::array<std::unique_ptr<TemporaryAddress>, 4> leases;
    ElevatedAddresses::Request req{};
    while (transfer(pipe, req, false)) {
        ElevatedAddresses::Reply reply{};
        try {
            if (req.operation == Operation::acquire) {
                const auto available = adapters();
                auto adapter = std::ranges::find_if(available, [&](const Adapter& item) {
                    return item.binding.index == req.adapter.index && item.binding.source == req.adapter.source;
                });
                auto slot = std::ranges::find_if(leases, [](const auto& lease) { return !lease; });
                if (slot == leases.end() || adapter == available.end() ||
                    req.subnet.prefix < 24 || req.subnet.prefix > 30 ||
                    (req.subnet.base & prefixMask(req.subnet.prefix)) != req.subnet.base ||
                    !validDeviceIp(req.subnet.first()))
                    throw Failure{L"临时地址请求无效 / Invalid temporary address request"};
                auto lease = std::make_unique<TemporaryAddress>();
                reply.binding = lease->acquire(*adapter, req.subnet, req.excluded, {});
                reply.slot = static_cast<unsigned>(slot - leases.begin() + 1);
                *slot = std::move(lease);
            } else {
                if (!req.slot || req.slot > leases.size() || !leases[req.slot-1])
                    throw Failure{L"地址租期已结束 / Address lease expired"};
                if (req.operation == Operation::release) leases[req.slot-1].reset();
                else if (req.operation == Operation::renew) leases[req.slot-1]->renew();
                else throw Failure{L"未知地址操作 / Unknown address operation"};
            }
        } catch (const Failure& e) {
            std::wcsncpy(reply.error, e.message.c_str(), std::size(reply.error) - 1);
        }
        if (!transfer(pipe, reply, true)) break;
    }
    CloseHandle(pipe);
    return 0;
}
}
