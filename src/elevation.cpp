#include "elevation.hpp"
#include "native.hpp"
#include <shellapi.h>
#include <algorithm>
#include <atomic>
#include <utility>
#include <cwchar>
#include <memory>
#include <thread>

namespace e1682 {
namespace {
enum class Operation : DWORD { startup, address, renewAddress, releaseAddress, capture, captureState, cancelCapture, pin, renewPin, releasePin, checkOwnedPin };
constexpr auto serviceLost = L"网络权限助手已断开 / Privileged network helper disconnected";
constexpr auto captureErrorText = L"ARP 抓包已占用 / ARP capture is busy";
constexpr auto invalidRequest = L"网络资源请求无效 / Invalid network resource request";

struct Handle {
    HANDLE value{};
    ~Handle() { if (value && value != INVALID_HANDLE_VALUE) CloseHandle(value); }
    Handle(const Handle&) = delete;
    Handle& operator=(const Handle&) = delete;
    explicit Handle(HANDLE handle) : value(handle) {}
    HANDLE release() { return std::exchange(value, nullptr); }
};
std::wstring pipeName(DWORD pid) {
    return L"\\\\.\\pipe\\E1682Config-Network-" + std::to_wstring(pid);
}
bool sameExecutable(HANDLE process) {
    wchar_t other[32768]{}, self[32768]{};
    DWORD size = static_cast<DWORD>(std::size(other));
    return QueryFullProcessImageNameW(process, 0, other, &size) &&
        GetModuleFileNameW(nullptr, self, static_cast<DWORD>(std::size(self))) &&
        CompareStringOrdinal(self, -1, other, -1, TRUE) == CSTR_EQUAL;
}
template<class T> bool transfer(HANDLE pipe, T& data, bool writing) {
    DWORD count{};
    return (writing ? WriteFile(pipe, &data, sizeof(data), &count, nullptr) :
                      ReadFile(pipe, &data, sizeof(data), &count, nullptr)) && count == sizeof(data);
}
bool pending(HANDLE pipe, DWORD& bytes) {
    return PeekNamedPipe(pipe, nullptr, 0, nullptr, &bytes, nullptr) != FALSE;
}
struct CaptureJob {
    Binding binding{};
    Ip ip{};
    std::wstring error;
    MacCandidates result{};
    bool cancelled{};
    std::atomic<bool> done{};
    std::jthread worker;

    CaptureJob(Binding source, Ip target, DWORD owner) : binding(source), ip(target), worker([this, owner](std::stop_token stop) {
        try { result = NativeCapture().scan(binding, ip, stop, owner); }
        catch (const Failure& failure) { error = failure.message; }
        catch (const Cancelled&) { cancelled = true; }
        catch (const std::exception&) { error = L"ARP 抓包处理失败 / ARP capture processing failed"; }
        done.store(true, std::memory_order_release);
    }) {}
};
struct PinSlot {
    std::unique_ptr<NeighborPin> pin;
    Clock::time_point expires{};
    Binding binding{};
    Endpoint endpoint{};
};
}
struct ElevatedNetwork::Request {
    Operation operation{};
    unsigned slot{};
    Binding binding{};
    Subnet subnet{};
    Ip ip{};
    Mac mac{};
    std::uint16_t port{};
};
struct ElevatedNetwork::Reply {
    unsigned slot{};
    Binding binding{};
    MacCandidates candidates{};
    bool busy{}, cancelled{};
    wchar_t error[192]{};
};
bool isElevated() {
    HANDLE raw{};
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &raw)) return false;
    Handle token(raw);
    TOKEN_ELEVATION elevation{};
    DWORD size{};
    return GetTokenInformation(token.value, TokenElevation, &elevation, sizeof(elevation), &size)
           && elevation.TokenIsElevated;
}
bool ElevatedNetwork::request() {
    const DWORD pid = GetCurrentProcessId();
    Handle pipe(CreateNamedPipeW(pipeName(pid).c_str(), PIPE_ACCESS_DUPLEX | FILE_FLAG_FIRST_PIPE_INSTANCE,
        PIPE_TYPE_MESSAGE | PIPE_READMODE_MESSAGE | PIPE_NOWAIT | PIPE_REJECT_REMOTE_CLIENTS,
        1, 1024, 1024, 0, nullptr));
    if (pipe.value == INVALID_HANDLE_VALUE) return false;
    wchar_t image[32768]{};
    const auto size = GetModuleFileNameW(nullptr, image, static_cast<DWORD>(std::size(image)));
    if (!size || size == std::size(image)) return false;
    const auto args = L"--network-helper " + std::to_wstring(pid);
    Handle child(nullptr);
    if (isElevated()) {
        auto command = L"\"" + std::wstring(image) + L"\" " + args;
        STARTUPINFOW startup{};
        startup.cb = sizeof(startup);
        PROCESS_INFORMATION created{};
        if (!CreateProcessW(image, command.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW,
                            nullptr, nullptr, &startup, &created)) return false;
        CloseHandle(created.hThread);
        child.value = created.hProcess;
    } else {
        SHELLEXECUTEINFOW info{};
        info.cbSize = sizeof(info);
        info.fMask = SEE_MASK_NOCLOSEPROCESS | SEE_MASK_NOASYNC | SEE_MASK_FLAG_NO_UI;
        info.lpVerb = L"runas";
        info.lpFile = image;
        info.lpParameters = args.c_str();
        info.nShow = SW_HIDE;
        if (!ShellExecuteExW(&info)) return false;
        child.value = info.hProcess;
    }
    const auto until = Clock::now() + 5s;
    while (Clock::now() < until && WaitForSingleObject(child.value, 20) == WAIT_TIMEOUT) {
        if (!ConnectNamedPipe(pipe.value, nullptr) && GetLastError() != ERROR_PIPE_CONNECTED) continue;
        ULONG client{};
        if (GetNamedPipeClientProcessId(pipe.value, &client) && client == GetProcessId(child.value)) {
            pipe_ = pipe.release();
            process_ = child.release();
            try { exchange({Operation::startup}); }
            catch (const Failure& failure) { startupIssue_ = failure.message; }
            return pipe_ != INVALID_HANDLE_VALUE;
        }
        DisconnectNamedPipe(pipe.value);
    }
    return false;
}
ElevatedNetwork::~ElevatedNetwork() {
    if (pipe_ != INVALID_HANDLE_VALUE) CloseHandle(pipe_);
    if (process_) CloseHandle(process_);
}
ElevatedNetwork::Reply ElevatedNetwork::exchange(const Request& request) {
    std::scoped_lock lock(mutex_);
    if (pipe_ == INVALID_HANDLE_VALUE) throw Failure{serviceLost};
    auto message = request;
    Reply reply{};
    constexpr auto responseBudget = addressDetectionBudget + 2s;
    const auto until = Clock::now() + responseBudget;
    if (transfer(pipe_, message, true)) {
        DWORD bytes{};
        while (pending(pipe_, bytes) && Clock::now() < until) {
            if (bytes >= sizeof(Reply) && transfer(pipe_, reply, false)) {
                if (*reply.error) throw Failure{reply.error};
                return reply;
            }
            if (WaitForSingleObject(process_, 15) != WAIT_TIMEOUT) break;
        }
    }
    // Once a request times out, a late reply must never be interpreted as a different operation.
    CloseHandle(std::exchange(pipe_, INVALID_HANDLE_VALUE));
    if (Clock::now() >= until && WaitForSingleObject(process_,0) == WAIT_TIMEOUT)
        throw Failure{L"网络权限助手响应超时 / Privileged network helper timed out"};
    throw Failure{serviceLost};
}
Binding ElevatedNetwork::acquire(const Adapter& adapter, Subnet subnet, Ip excluded, unsigned& handle) {
    const auto reply = exchange({Operation::address, 0, adapter.binding, subnet, excluded});
    handle = reply.slot;
    return reply.binding;
}
void ElevatedNetwork::renew(unsigned handle) { exchange({Operation::renewAddress, handle}); }
void ElevatedNetwork::release(unsigned handle) noexcept {
    try { exchange({Operation::releaseAddress, handle}); } catch (...) {}
}
MacCandidates ElevatedNetwork::collect(Binding binding, Ip target, std::stop_token stop) {
    if (stop.stop_requested()) throw Cancelled{};
    exchange({Operation::capture, 0, binding, {}, target});
    auto until = Clock::now() + 16s;
    bool cancelling = false, timedOut = false;
    for (;;) {
        if ((stop.stop_requested() || Clock::now() >= until) && !cancelling) {
            timedOut = !stop.stop_requested();
            exchange({Operation::cancelCapture});
            cancelling = true;
            until = Clock::now() + 9s;
        }
        const auto reply = exchange({Operation::captureState});
        if (!reply.busy || (cancelling && Clock::now() >= until)) {
            if (timedOut) throw Failure{L"ARP 抓包超时 / ARP capture timed out"};
            if (reply.cancelled || stop.stop_requested()) throw Cancelled{};
            return reply.candidates;
        }
        std::this_thread::sleep_for(60ms);
    }
}
unsigned ElevatedNetwork::pin(Binding binding, Endpoint endpoint, const Mac& mac) {
    return exchange({Operation::pin, 0, binding, {}, endpoint.ip, mac, endpoint.port}).slot;
}
void ElevatedNetwork::checkPin(Binding binding, Endpoint endpoint, const Mac& mac, unsigned owned) {
    if (owned) exchange({Operation::checkOwnedPin, owned, binding, {}, endpoint.ip, mac, endpoint.port});
    else NetworkService::checkPin(binding, endpoint, mac);
}
void ElevatedNetwork::renewPin(unsigned handle) { exchange({Operation::renewPin, handle}); }
void ElevatedNetwork::releasePin(unsigned handle) { exchange({Operation::releasePin, handle}); }

int serveNetworkRequests(DWORD parent) {
    if (!isElevated()) return 1;
    Handle client(OpenProcess(SYNCHRONIZE | PROCESS_QUERY_LIMITED_INFORMATION, FALSE, parent));
    if (!client.value || !sameExecutable(client.value)) return 1;
    Handle pipe(CreateFileW(pipeName(parent).c_str(), GENERIC_READ | GENERIC_WRITE, 0, nullptr,
        OPEN_EXISTING, SECURITY_SQOS_PRESENT | SECURITY_IDENTIFICATION, nullptr));
    if (pipe.value == INVALID_HANDLE_VALUE) return 1;
    ULONG server{};
    DWORD mode = PIPE_READMODE_MESSAGE | PIPE_NOWAIT;
    if (!GetNamedPipeServerProcessId(pipe.value, &server) || server != parent ||
        !SetNamedPipeHandleState(pipe.value, &mode, nullptr, nullptr)) return 1;
    // The registry journal belongs to one helper. Other windows can fall back to TCP.
    Handle single(CreateMutexW(nullptr, TRUE, L"Global\\E1682Config-NativeNetwork"));
    const bool ownsJournal = single.value && GetLastError() != ERROR_ALREADY_EXISTS;
    std::wstring neighborError, traceError;
    if (ownsJournal) {
        try { NeighborPin::recover(); } catch (const Failure& failure) { neighborError = failure.message; }
        try { NativeCapture::recover(); } catch (const Failure& failure) { traceError = failure.message; }
        try { recoverTemporaryAddresses(); } catch (const Failure& failure) {
            if (neighborError.empty()) neighborError = failure.message;
        }
    } else {
        neighborError = traceError = L"另一窗口正在管理本机网络资源 / Another window owns the local network resources";
    }
    std::array<std::unique_ptr<TemporaryAddress>, 8> addresses;
    std::array<PinSlot, 4> pins;
    std::unique_ptr<CaptureJob> capture;
    auto handle = [](unsigned slot, auto& entries) -> decltype(auto) {
        if (!slot || slot > entries.size()) throw Failure{invalidRequest};
        return (entries[slot - 1]);
    };
    auto abortPin = [&](PinSlot& entry) {
        try { abortOwnedTcp(parent, entry.binding, entry.endpoint); }
        catch (const Failure& failure) { neighborError = failure.message; }
        try { entry.pin->release(); }
        catch (const Failure& failure) { neighborError = failure.message; }
        entry.pin.reset();
    };
    while (WaitForSingleObject(client.value, 0) == WAIT_TIMEOUT) {
        for (auto& entry : pins) {
            if (entry.pin && Clock::now() >= entry.expires) abortPin(entry);
        }
        DWORD bytes{};
        if (!pending(pipe.value, bytes)) break;
        if (bytes < sizeof(ElevatedNetwork::Request)) {
            std::this_thread::sleep_for(20ms);
            continue;
        }
        ElevatedNetwork::Request req{};
        if (!transfer(pipe.value, req, false)) break;
        ElevatedNetwork::Reply reply{};
        try {
            switch (req.operation) {
            case Operation::startup:
                if (!neighborError.empty()) throw Failure{neighborError};
                if (!traceError.empty()) throw Failure{traceError};
                break;
            case Operation::address: {
                const auto available = adapters();
                const auto adapter = std::ranges::find_if(available, [&](const Adapter& item) {
                    return item.binding.index == req.binding.index && item.binding.source == req.binding.source;
                });
                auto slot = std::ranges::find_if(addresses, [](const auto& lease) { return !lease; });
                if (slot == addresses.end() || adapter == available.end() || !ownsJournal ||
                    req.subnet.prefix < 24 || req.subnet.prefix > 30 ||
                    (req.subnet.base & prefixMask(req.subnet.prefix)) != req.subnet.base ||
                    !validDeviceIp(req.subnet.first()))
                    throw Failure{invalidRequest};
                auto lease = std::make_unique<TemporaryAddress>(nullptr, true);
                reply.binding = lease->acquire(*adapter, req.subnet, req.ip, {});
                reply.slot = static_cast<unsigned>(slot - addresses.begin() + 1);
                *slot = std::move(lease);
                break;
            }
            case Operation::releaseAddress:
            case Operation::renewAddress: {
                auto& entry = handle(req.slot, addresses);
                if (!entry) throw Failure{L"地址租期已结束 / Address lease expired"};
                if (req.operation == Operation::releaseAddress) entry.reset();
                else entry->renew();
                break;
            }
            case Operation::capture:
                if (!traceError.empty()) throw Failure{traceError};
                if (!neighborError.empty()) throw Failure{neighborError};
                if (req.ip != factoryIp || capture) throw Failure{captureErrorText};
                NeighborPin::check(req.binding, req.ip, parent);
                capture = std::make_unique<CaptureJob>(req.binding, req.ip, parent);
                break;
            case Operation::captureState:
                if (!capture) throw Failure{invalidRequest};
                reply.busy = !capture->done.load(std::memory_order_acquire);
                if (!reply.busy) {
                    reply.candidates = capture->result;
                    reply.cancelled = capture->cancelled;
                    const auto error = std::move(capture->error);
                    capture.reset();
                    if (!error.empty()) throw Failure{error};
                }
                break;
            case Operation::cancelCapture:
                if (capture) capture->worker.request_stop();
                break;
            case Operation::pin: {
                if (!neighborError.empty()) throw Failure{neighborError};
                if (capture && !capture->done.load(std::memory_order_acquire) &&
                    capture->binding.index == req.binding.index && capture->ip == req.ip)
                    throw Failure{L"目标正在执行原生搜索 / Target native scan is still running"};
                auto slot = std::ranges::find_if(pins, [](const auto& entry) { return !entry.pin; });
                if (slot == pins.end() || !req.port) throw Failure{invalidRequest};
                slot->pin = std::make_unique<NeighborPin>(req.binding, req.ip, req.mac, parent);
                slot->expires = Clock::now() + 10s;
                slot->binding = req.binding;
                slot->endpoint = {req.ip, req.port};
                reply.slot = static_cast<unsigned>(slot - pins.begin() + 1);
                break;
            }
            case Operation::checkOwnedPin: {
                if (!neighborError.empty()) throw Failure{neighborError};
                auto& entry = handle(req.slot, pins);
                if (!entry.pin || entry.binding.index != req.binding.index ||
                    entry.endpoint.ip != req.ip || !req.port) throw Failure{invalidRequest};
                entry.pin->verify();
                NeighborPin::check(req.binding, req.ip, parent, true);
                break;
            }
            case Operation::releasePin:
            case Operation::renewPin: {
                auto& entry = handle(req.slot, pins);
                if (!entry.pin) throw Failure{L"临时邻居租期已结束 / Neighbor lease expired"};
                if (req.operation == Operation::releasePin) {
                    entry.pin->release();
                    entry.pin.reset();
                } else {
                    entry.pin->verify();
                    entry.expires = Clock::now() + 10s;
                }
                break;
            }
            default: throw Failure{invalidRequest};
            }
        } catch (const Failure& failure) {
            std::wcsncpy(reply.error, failure.message.c_str(), std::size(reply.error) - 1);
        } catch (const std::exception&) {
            std::wcsncpy(reply.error, invalidRequest, std::size(reply.error) - 1);
        }
        if (!transfer(pipe.value, reply, true)) break;
    }
    // If the owner is alive but lost IPC, abort only its exact target sockets before releasing the pins.
    for (auto& entry : pins) {
        if (entry.pin && WaitForSingleObject(client.value, 0) == WAIT_TIMEOUT) abortPin(entry);
        else entry.pin.reset();
    }
    if (capture) {
        capture->worker.request_stop();
        capture.reset();
    }
    return 0;
}
}
