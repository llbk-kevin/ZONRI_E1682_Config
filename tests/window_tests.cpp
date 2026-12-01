#include "window.hpp"
#include "dialogs.h"
#include <commctrl.h>
#include <atomic>
#include <iostream>
#include <stdexcept>

using namespace e1682;
namespace {
std::atomic<unsigned> lookups{}, opens{};
std::atomic<UpdateState> response{UpdateState::current};
std::wstring openedUrl;
std::mutex urlMutex;
void check(bool value, const char* message) { if (!value) throw std::runtime_error(message); }
template<class Predicate> void wait(Predicate predicate, const char* message) {
    const auto deadline = Clock::now() + 5s;
    do {
        if (predicate()) return;
        std::this_thread::sleep_for(15ms);
    } while (Clock::now() < deadline);
    throw std::runtime_error(message);
}
struct Search { const wchar_t* type; int control; HWND result{}; };
HWND find(const wchar_t* type, int control = 0) {
    Search search{type, control};
    EnumWindows([](HWND w, LPARAM data) -> BOOL {
        auto& f = *reinterpret_cast<Search*>(data);
        DWORD pid{};
        wchar_t cls[80]{};
        GetWindowThreadProcessId(w, &pid);
        GetClassNameW(w, cls, 80);
        if (pid != GetCurrentProcessId() || std::wstring_view(cls) != f.type ||
            (f.control && !GetDlgItem(w, f.control))) return TRUE;
        f.result = w;
        return FALSE;
    }, reinterpret_cast<LPARAM>(&search));
    return search.result;
}
std::wstring text(HWND w, int id) {
    wchar_t value[256]{};
    SendDlgItemMessageW(w, id, WM_GETTEXT, 256, reinterpret_cast<LPARAM>(value));
    return value;
}
RECT bounds(HWND w) { RECT r{}; GetWindowRect(w,&r); return r; }
void command(HWND w, int id) { PostMessageW(w, WM_COMMAND, id, 0); }
void exercise(HWND w) {
    check(text(w,109) == L"连接" && GetMenuItemCount(GetMenu(w)) == 3, "Chinese startup and native menu");
    command(w,501);
    wait([&]{ return text(w,109)==L"Connect"; }, "language switch");
    HWND list = GetDlgItem(w,106);
    for (int i = 0; i < 18; ++i) {
        LVITEMW row{}; row.mask = LVIF_TEXT; row.iItem = i; row.pszText = const_cast<wchar_t*>(L"test");
        ListView_InsertItem(list,&row);
    }
    for (int dpi : {96,120,144}) {
        RECT r{5,5,5+MulDiv(925,dpi,96),5+MulDiv(690,dpi,96)};
        SendMessageW(w, WM_DPICHANGED, MAKELONG(dpi,dpi), reinterpret_cast<LPARAM>(&r));
        wait([&] {
            RECT c{}; GetClientRect(list,&c);
            int total = 0;
            for (int i=0;i<4;++i) total += ListView_GetColumnWidth(list,i);
            return total <= c.right && total >= c.right-2 && !(GetWindowLongW(list,GWL_STYLE)&WS_HSCROLL);
        }, "horizontal list scrollbar or unfilled columns");
        auto first=bounds(GetDlgItem(w,116));
        for (int field=117;field<=120;++field) {
            auto row=bounds(GetDlgItem(w,field));
            check(row.left==first.left && row.right==first.right && row.top>first.top, "network field grid");
        }
        check(bounds(GetDlgItem(w,125)).left==first.left &&
              bounds(GetDlgItem(w,127)).left==bounds(GetDlgItem(w,107)).left,"sampling grid");
        check((GetWindowLongW(list,GWL_STYLE)&WS_VSCROLL)!=0, "vertical overflow not exercised");
    }
    check(!(GetWindowLongW(GetDlgItem(w,115),GWL_STYLE)&WS_VISIBLE), "advanced details start closed");
    command(w,135);
    wait([&]{return GetWindowLongW(GetDlgItem(w,115),GWL_STYLE)&WS_VISIBLE;},"expand advanced details");
    check(!(GetWindowLongW(GetDlgItem(w,130),GWL_STYLE)&WS_VISIBLE) &&
           (GetWindowLongW(GetDlgItem(w,136),GWL_STYLE)&WS_VISIBLE), "idle progress has no active animation");
    check(lookups==0 && opens==0,"startup triggered network or browser");
    command(w,503);
    HWND dialog{};
    wait([&]{return (dialog=find(L"#32770",IDC_UPDATE))!=nullptr;},"about dialog");
    std::this_thread::sleep_for(170ms);
    check(lookups==0 && opens==0,"opening About triggered network or browser");
    unsigned attempts=0;
    for (auto state:{UpdateState::current,UpdateState::ahead,UpdateState::failed,UpdateState::newer}) {
        response=state;
        const unsigned expected=++attempts;
        command(dialog,IDC_UPDATE);
        wait([&]{return lookups==expected && IsWindowEnabled(GetDlgItem(dialog,IDC_UPDATE));},"explicit update check");
        const auto status=text(dialog,IDC_DIALOG_STATUS);
        if (state==UpdateState::current) check(status.find(L"latest version")!=status.npos,"current status");
        if (state==UpdateState::ahead) check(status.find(L"newer than")!=status.npos,"local version ahead");
        if (state==UpdateState::failed) check(status.find(L"failed")!=status.npos,"offline error and retry");
        check(opens==(state==UpdateState::newer ? 1u:0u), "release browser trigger");
    }
    { std::scoped_lock lock(urlMutex); check(openedUrl==std::wstring(repositoryUrl)+L"/releases/tag/v0.4.0","exact release URL"); }
    command(dialog,IDOK);
    wait([&]{return !IsWindow(dialog);},"close About");
}
}
int main() {
    Winsock winsock;
    AboutActions actions;
    actions.check=[] {
        ++lookups;
        std::this_thread::sleep_for(40ms);
        return UpdateResult{response.load(),L"v0.4.0"};
    };
    actions.open=[](HWND,const std::wstring& url) {
        std::scoped_lock lock(urlMutex);
        openedUrl=url; ++opens; return true;
    };
    std::atomic<bool> passed{};
    std::jthread tester([&] {
        HWND w{};
        try {
            wait([&]{return (w=find(L"E1682ConfigWindow",109))!=nullptr && text(w,109)==L"连接";},"window startup");
            exercise(w);
            passed=true;
        } catch (const std::exception& e) { std::cerr<<e.what()<<'\n'; }
        if (auto dialog=find(L"#32770")) command(dialog,IDCANCEL);
        if (w) PostMessageW(w,WM_CLOSE,0,0);
    });
    const auto result=runWindow(GetModuleHandleW(nullptr),SW_HIDE,false,nullptr,actions);
    tester.join();
    if (passed) std::cout<<"DPI 96/120/144, field alignment, native menus, idle progress and manual update transitions passed\n";
    return passed ? result : 1;
}
