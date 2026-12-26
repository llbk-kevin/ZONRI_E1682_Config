// Standalone diagnostic front end. Only our own UI thread is subclassed.
#include "window.hpp"
#include <commctrl.h>
#include <cstdio>
#include <cstdlib>
#include <string_view>
#include <vector>

namespace {
constexpr UINT startProbe = WM_APP + 0xc1;
constexpr UINT stopProbe = WM_APP + 0xc4;
constexpr UINT resizeProbe = WM_APP + 0xc5;
struct Timing { UINT message; long long begin, end, exclusive; int control; };
std::vector<Timing> timings;
bool collecting{};
bool overflow{};
long long nested{}, cpuBegin{}, cpuEnd{};
long long cpu() {
    FILETIME created{}, exited{}, kernel{}, user{};
    if (!GetThreadTimes(GetCurrentThread(), &created, &exited, &kernel, &user)) return 0;
    const auto ticks = [](FILETIME t) { return (static_cast<long long>(t.dwHighDateTime)<<32) + t.dwLowDateTime; };
    return ticks(kernel) + ticks(user);
}
long long now() {
    LARGE_INTEGER v{};
    QueryPerformanceCounter(&v);
    return v.QuadPart;
}
LRESULT CALLBACK profile(HWND window, UINT message, WPARAM w, LPARAM l, UINT_PTR, DWORD_PTR child) {
    if (!child && message == startProbe) {
        collecting = true;
        timings.clear();
        cpuBegin = cpu();
        return 1;
    }
    if (!child && message == stopProbe) {
        cpuEnd = cpu();
        collecting = false;
        return 1;
    }
    if (!collecting) return DefSubclassProc(window,message,w,l);
    const auto parentTime = nested;
    nested = 0;
    const auto begin = now();
    LRESULT result{};
    if (!child && message == resizeProbe) {
        result = SetWindowPos(window,nullptr,0,0,static_cast<int>(w),static_cast<int>(l),
                              SWP_NOZORDER | SWP_NOMOVE | SWP_NOACTIVATE);
    } else {
        result = DefSubclassProc(window,message,w,l);
    }
    const auto end = now();
    if (timings.size() < timings.capacity())
        timings.push_back({message,begin,end,end-begin-nested,child ? GetDlgCtrlID(window) : -1});
    else overflow = true;
    nested = parentTime + end - begin;
    return result;
}
void CALLBACK install(HWND,UINT,UINT_PTR timer,DWORD) {
    bool installed{};
    EnumThreadWindows(GetCurrentThreadId(),[](HWND candidate,LPARAM ok) -> BOOL {
        wchar_t name[64]{};
        GetClassNameW(candidate,name,64);
        if (std::wstring_view(name)!=L"E1682ConfigWindow") return TRUE;
        *reinterpret_cast<bool*>(ok) = SetWindowSubclass(candidate,profile,9,0) != FALSE;
        EnumChildWindows(candidate, [](HWND child, LPARAM) -> BOOL {
            SetWindowSubclass(child, profile, 9, 1);
            return TRUE;
        }, 0);
        return FALSE;
    },reinterpret_cast<LPARAM>(&installed));
    if (installed) KillTimer(nullptr,timer);
}
}
int WINAPI wWinMain(HINSTANCE instance,HINSTANCE,PWSTR,int) {
    e1682::Winsock wsa;
    e1682::AboutActions about;
    wchar_t file[MAX_PATH]{};
    const auto size = GetEnvironmentVariableW(L"E1682_PROFILE_CSV",file,MAX_PATH);
    if (!size || size>=MAX_PATH) return 2;
    timings.reserve(250000);
    if (!SetTimer(nullptr,0,15,install)) return 3;
    const auto code = e1682::runWindow(instance,SW_HIDE,false,nullptr,about);
    FILE* log = _wfopen(file,L"wb");
    if (!log) return 4;
    std::fprintf(log,"message,begin,end,exclusive,control\n");
    for (const auto& t:timings) std::fprintf(log,"%u,%lld,%lld,%lld,%d\n",t.message,t.begin,t.end,t.exclusive,t.control);
    if (std::fclose(log) || overflow || timings.empty()) return 5;
    log = _wfopen((std::wstring(file)+L".cpu").c_str(),L"wb");
    if (!log) return 6;
    std::fprintf(log,"%lld\n",cpuEnd-cpuBegin);
    if (std::fclose(log)) return 7;
    return code;
}
