#include "window.hpp"
#include "version.h"
#include "appearance.hpp"
#include <commctrl.h>
#include <algorithm>
#include <atomic>
#include <iostream>
#include <cstdlib>
#include <filesystem>
#include <fstream>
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
void checkIcons(HWND w) {
    for (auto type : {ICON_SMALL, ICON_BIG}) {
        const int size = GetSystemMetricsForDpi(type == ICON_SMALL ? SM_CXSMICON : SM_CXICON, GetDpiForWindow(w));
        auto actual = reinterpret_cast<HICON>(SendMessageW(w, WM_GETICON, type, 0));
        check(actual && actual == appIcon(size), "window is not using the application icon");
    }
}
void resources() {
    auto module = GetModuleHandleW(nullptr);
    auto group = FindResourceW(module, MAKEINTRESOURCEW(IDI_E1682), RT_GROUP_ICON);
    check(group && SizeofResource(module, group) == 6 + 9 * 14, "nine-size icon group");
    auto bytes = static_cast<const BYTE*>(LockResource(LoadResource(module, group)));
    constexpr int sizes[]{16,20,24,32,40,48,64,128,256};
    for (int i = 0; i < 9; ++i) {
        const auto entry = bytes + 6 + i * 14;
        check((entry[0] ? entry[0] : 256) == sizes[i] && entry[0] == entry[1], "embedded icon dimensions");
        check(FindResourceW(module, MAKEINTRESOURCEW(MAKEWORD(entry[12],entry[13])), RT_ICON), "missing icon image");
    }
}
void activateLink(HWND dlg, int index) {
    auto links = GetDlgItem(dlg, IDC_ABOUT_LINKS);
    SendMessageW(dlg, WM_NEXTDLGCTL, reinterpret_cast<WPARAM>(links), TRUE);
    LITEM item{};
    item.mask = LIF_ITEMINDEX | LIF_STATE;
    item.iLink = index;
    item.stateMask = item.state = LIS_FOCUSED;
    check(SendMessageW(links, LM_SETITEM, 0, reinterpret_cast<LPARAM>(&item)), "focus link");
    PostMessageW(links, WM_KEYDOWN, VK_RETURN, 1);
    PostMessageW(links, WM_KEYUP, VK_RETURN, 0xc0000001);
}
void checkCentered(HWND owner, HWND dlg) {
    const auto a = bounds(owner), b = bounds(dlg);
    MONITORINFO info{};
    info.cbSize = sizeof(info);
    GetMonitorInfoW(MonitorFromWindow(owner, MONITOR_DEFAULTTONEAREST), &info);
    const auto area = info.rcWork;
    const auto x = std::clamp((a.left + a.right - (b.right - b.left)) / 2, area.left, area.right - (b.right - b.left));
    const auto y = std::clamp((a.top + a.bottom - (b.bottom - b.top)) / 2, area.top, area.bottom - (b.bottom - b.top));
    check(std::abs(b.left - x) <= 1 && std::abs(b.top - y) <= 1, "owner center or work area clamp");
}
const wchar_t* screenshots = _wgetenv(L"E1682_SCREENSHOTS");
using Edges = std::array<DWORD, 18>;
using SubnetEdges = std::array<DWORD, 12>;
Edges saveWindow(HWND w, const std::wstring& name, bool checkFilters = false, SubnetEdges* subnetEdges = nullptr) {
    Edges edges{};
    if (!screenshots || !*screenshots) return edges;
    auto r=bounds(w);
    const int width=r.right-r.left, height=r.bottom-r.top;
    HDC dc=CreateCompatibleDC(nullptr);
    BITMAPINFO info{};
    info.bmiHeader.biSize=sizeof(BITMAPINFOHEADER);
    info.bmiHeader.biWidth=width;
    info.bmiHeader.biHeight=-height;
    info.bmiHeader.biPlanes=1;
    info.bmiHeader.biBitCount=32;
    void* pixels{};
    auto bitmap=CreateDIBSection(dc,&info,DIB_RGB_COLORS,&pixels,nullptr,0);
    check(dc && bitmap,"create screenshot surface");
    auto old=SelectObject(dc,bitmap);
    auto printed=PrintWindow(w,dc,2);
    GdiFlush();
    std::filesystem::path dir(screenshots);
    std::filesystem::create_directories(dir);
    std::ofstream out(dir/(name+L".bmp"),std::ios::binary);
    BITMAPFILEHEADER head{};
    head.bfType=0x4d42;
    head.bfOffBits=sizeof(head)+sizeof(info.bmiHeader);
    head.bfSize=head.bfOffBits+4*width*height;
    out.write(reinterpret_cast<const char*>(&head),sizeof(head));
    out.write(reinterpret_cast<const char*>(&info.bmiHeader),sizeof(info.bmiHeader));
    out.write(static_cast<const char*>(pixels),4*width*height);
    if (checkFilters) {
        unsigned n=0;
        for (int id : {100,101}) {
            const auto filter=bounds(GetDlgItem(w,id));
            for (int part : {1,3,5}) {
                int x=filter.left-r.left+(filter.right-filter.left)*part/6;
                int y=filter.top-r.top;
                auto at=[&](int row){return static_cast<DWORD*>(pixels)[row*width+x]&0xffffff;};
                edges[n++]=at(y-2);
                edges[n++]=at(y);
                edges[n++]=at(y+1);
            }
        }
    }
    if (subnetEdges) {
        auto field = bounds(GetDlgItem(w,102));
        OffsetRect(&field,-r.left,-r.top);
        auto pixel = [&](int x, int y) { return static_cast<DWORD*>(pixels)[y*width+x]&0xffffff; };
        unsigned slot = 0;
        for (int side = 0; side < 4; ++side) {
            for (int part : {1,2,3}) {
                const int x = side < 2 ? (side == 0 ? field.left : field.right - 1)
                                       : field.left + (field.right - field.left) * part / 4;
                const int y = side >= 2 ? (side == 2 ? field.top : field.bottom - 1)
                                       : field.top + (field.bottom - field.top) * part / 4;
                const int dx = side == 0 ? 1 : side == 1 ? -1 : 0;
                const int dy = side == 2 ? 1 : side == 3 ? -1 : 0;
                check(x-dx>=0 && x-dx<width && y-dy>=0 && y-dy<height &&
                      x+4*dx>=0 && x+4*dx<width && y+4*dy>=0 && y+4*dy<height, "capture contains full subnet field");
                const auto background = pixel(x-dx,y-dy);
                const auto inside = pixel(x+4*dx,y+4*dy);
                DWORD edge = 0xffffffff;
                for (int offset=0; offset<3; ++offset) {
                    const auto color = pixel(x+offset*dx,y+offset*dy);
                    if (color != background && color != inside) { edge = color; break; }
                }
                (*subnetEdges)[slot++] = edge;
            }
        }
    }
    SelectObject(dc,old);
    DeleteObject(bitmap);
    DeleteDC(dc);
    check(printed && out.good(),"save window screenshot");
    return edges;
}
void checkUncovered(HWND w, const std::wstring& suffix) {
    const auto first=saveWindow(w,L"main-"+suffix,true);
    for (unsigned i=0;i<first.size();i+=3)
        check(first[i]!=first[i+1],"missing filter top border before pointer input");
    auto a=bounds(GetDlgItem(w,100)), b=bounds(GetDlgItem(w,101));
    HWND cover=CreateWindowExW(WS_EX_TOOLWINDOW|WS_EX_NOACTIVATE,L"STATIC",L"",WS_POPUP,
                               a.left-2,a.top-2,b.right-a.left+4,b.bottom-a.top+4,w,nullptr,GetModuleHandleW(nullptr),nullptr);
    check(cover!=nullptr,"create cover window");
    ShowWindow(cover,SW_SHOWNOACTIVATE);
    UpdateWindow(cover);
    DestroyWindow(cover);
    RedrawWindow(w,nullptr,nullptr,RDW_UPDATENOW|RDW_ALLCHILDREN|RDW_INVALIDATE);
    check(saveWindow(w,L"uncovered-"+suffix,true)==first,"filter top border changed after occlusion");
}
void checkSubnetBorder(HWND w, int dpi, bool english) {
    auto scope = GetDlgItem(w,101);
    auto field = GetDlgItem(w,102);
    const auto suffix = std::to_wstring(dpi) + (english ? L"-en" : L"-zh");
    const auto choice = [&](int index) {
        SendMessageW(scope,CB_SETCURSEL,index,0);
        SendMessageW(w,WM_COMMAND,MAKEWPARAM(101,CBN_SELCHANGE),reinterpret_cast<LPARAM>(scope));
    };
    const auto take = [&](const std::wstring& name) {
        SubnetEdges samples{};
        saveWindow(w,name+suffix,false,&samples);
        check(std::ranges::none_of(samples,[](DWORD color) { return color == 0xffffffff; }),
              "custom subnet field border is incomplete");
        return samples;
    };
    choice(2);
    check(IsWindowVisible(field) && (GetWindowLongW(field,GWL_EXSTYLE)&WS_EX_CLIENTEDGE), "visible native subnet edge");
    const auto boundary = bounds(field);
    POINT mouse{};
    GetCursorPos(&mouse);
    check(!PtInRect(&boundary,mouse),"pointer must remain outside custom subnet field");
    const auto first = take(L"subnet-first-");
    HWND cover = CreateWindowExW(WS_EX_TOOLWINDOW|WS_EX_NOACTIVATE,L"STATIC",L"",WS_POPUP,
                                 boundary.left-2,boundary.top-2,boundary.right-boundary.left+4,
                                 boundary.bottom-boundary.top+4,w,nullptr,GetModuleHandleW(nullptr),nullptr);
    check(cover!=nullptr,"subnet cover");
    ShowWindow(cover,SW_SHOWNOACTIVATE);
    UpdateWindow(cover);
    DestroyWindow(cover);
    check(take(L"subnet-uncovered-")==first,"subnet border changed after occlusion");

    // Keyboard focus may change the theme color. Leaving the field must restore all four edges.
    const DWORD reader = GetCurrentThreadId(), ui = GetWindowThreadProcessId(w,nullptr);
    check(AttachThreadInput(reader,ui,TRUE),"attach subnet focus test");
    SetFocus(field);
    const bool focused = GetFocus()==field;
    SetFocus(scope);
    const bool blurred = GetFocus()==scope;
    AttachThreadInput(reader,ui,FALSE);
    check(focused && blurred,"subnet field received and released keyboard focus");
    take(L"subnet-unfocused-");
    RECT original = bounds(w);
    SetWindowPos(w,nullptr,original.left,original.top,original.right-original.left+MulDiv(29,dpi,96),
                 original.bottom-original.top,SWP_NOACTIVATE|SWP_NOZORDER);
    RedrawWindow(w,nullptr,nullptr,RDW_UPDATENOW|RDW_ALLCHILDREN);
    std::this_thread::sleep_for(70ms);
    take(L"subnet-resized-");
    SetWindowPos(w,nullptr,original.left,original.top,MulDiv(750,dpi,96),
                 MulDiv(550,dpi,96),SWP_NOACTIVATE|SWP_NOZORDER);
    SendMessageW(w,WM_HSCROLL,SB_RIGHT,0);
    RedrawWindow(w,nullptr,nullptr,RDW_UPDATENOW|RDW_ALLCHILDREN);
    std::this_thread::sleep_for(70ms);
    take(L"subnet-scrolled-");
    SetWindowPos(w,nullptr,original.left,original.top,original.right-original.left,
                 original.bottom-original.top,SWP_NOACTIVATE|SWP_NOZORDER);
    SendMessageW(w,WM_HSCROLL,SB_LEFT,0);
    choice(0);
    check(!IsWindowVisible(field),"custom subnet was not hidden");
    choice(2);
    take(L"subnet-restored-");
    choice(0);
}
void scaleDialog(HWND dialog, int dpi) {
    const auto initial=GetDpiForWindow(dialog);
    if (initial==static_cast<UINT>(dpi)) {
        std::this_thread::sleep_for(180ms);
        return;
    }
    const auto original=bounds(dialog);
    SIZE size{original.right-original.left,original.bottom-original.top};
    if (!SendMessageW(dialog,WM_GETDPISCALEDSIZE,dpi,reinterpret_cast<LPARAM>(&size))) {
        size.cx=MulDiv(size.cx,dpi,initial);
        size.cy=MulDiv(size.cy,dpi,initial);
    }
    RECT rect{original.left,original.top,original.left+size.cx,original.top+size.cy};
    SendMessageW(dialog,WM_DPICHANGED,MAKELONG(dpi,dpi),reinterpret_cast<LPARAM>(&rect));
    std::this_thread::sleep_for(180ms);
    RedrawWindow(dialog,nullptr,nullptr,RDW_UPDATENOW|RDW_ALLCHILDREN|RDW_INVALIDATE|RDW_ERASE);
}

void checkStatusBar(HWND w, int dpi) {
    const auto bar = GetDlgItem(w, 112);
    wchar_t className[32]{};
    GetClassNameW(bar, className, static_cast<int>(std::size(className)));
    check(std::wstring_view(className) == STATUSCLASSNAMEW &&
          SendMessageW(bar, SB_GETPARTS, 0, 0) == 5, "native status bar with connection path and a margin");
    RECT client{};
    GetClientRect(w, &client);
    MapWindowPoints(w, nullptr, reinterpret_cast<POINT*>(&client), 2);
    check(GetTopWindow(w) == bar, "scrollable siblings can paint over the status bar");
    const auto footer = bounds(bar);
    check(footer.left == client.left && footer.right == client.right &&
          footer.bottom == client.bottom && footer.top < footer.bottom,
          "status bar stays within the client bottom");
    RECT part[5]{};
    for (int i = 0; i < 5; ++i)
        check(SendMessageW(bar, SB_GETRECT, i, reinterpret_cast<LPARAM>(&part[i])) != FALSE &&
              part[i].left < part[i].right && (i == 0 || part[i].left >= part[i-1].right),
              "status panes overlap or have no width");
    const int inset = part[1].left + 2;
    check(std::abs(inset - MulDiv(12, dpi, 96)) <= MulDiv(4, dpi, 96),
          "connection status aligns with the section inset");
    const auto margin = SendMessageW(bar, SB_GETTEXTLENGTHW, 0, 0);
    check(LOWORD(margin) == 0 && (HIWORD(margin) & SBT_NOBORDERS), "empty leading pane is borderless");
    wchar_t status[1024]{}, tooltip[1024]{};
    auto present = SendMessageW(bar, SB_GETTEXTW, 1, reinterpret_cast<LPARAM>(status));
    SendMessageW(bar, SB_GETTIPTEXTW, MAKEWPARAM(1, std::size(tooltip)), reinterpret_cast<LPARAM>(tooltip));
    check(LOWORD(present) && std::wstring_view(status) == tooltip, "connection status has complete tooltip text");
}

void checkStatusUpdates(HWND w, bool english) {
    const auto bar = GetDlgItem(w, 112);
    const auto geometry = [&] {
        std::vector<LONG> values;
        for (int id : {106,112,128,200,201}) {
            const auto rect = bounds(GetDlgItem(w,id));
            values.insert(values.end(), {rect.left, rect.top, rect.right, rect.bottom});
        }
        values.push_back(GetWindowLongW(w,GWL_STYLE) & (WS_HSCROLL|WS_VSCROLL));
        for (int axis : {SB_HORZ,SB_VERT}) {
            SCROLLINFO info{};
            info.cbSize = sizeof(info);
            info.fMask = SIF_RANGE | SIF_PAGE | SIF_POS;
            GetScrollInfo(w,axis,&info);
            values.insert(values.end(), {info.nMin, info.nMax, static_cast<LONG>(info.nPage), info.nPos});
        }
        return values;
    };
    const auto original = geometry();
    const auto progress = text(w,131);
    SetDlgItemTextW(w,131,english ? L"Checked 508 / 508     Found 3" : L"已检查 508 / 508     发现 3");
    for (const auto* note : {english ? L"Verifying devices that share an IP" : L"正在核验同 IP 设备",
                            english ? L"Native discovery unavailable; used TCP search: permission denied" :
                                      L"原生发现不可用，已使用 TCP 搜索：缺少权限", L""}) {
        SendMessageW(bar, SB_SETTEXTW, 3, reinterpret_cast<LPARAM>(note));
        const HWND last = GetDlgItem(w,128);
        RedrawWindow(bar,nullptr,nullptr,RDW_UPDATENOW|RDW_INVALIDATE);
        check(IsWindow(last) && geometry() == original, "search status changes content or scroll geometry");
    }
    SetDlgItemTextW(w,131,progress.c_str());
}
void checkLayout(HWND w, HWND list, int dpi) {
    const auto running = bounds(GetDlgItem(w,130)), idle = bounds(GetDlgItem(w,136));
    check(!IsRectEmpty(&running) && EqualRect(&running,&idle), "search and idle bars share the initial layout");
    auto r = [&](int id) { return bounds(GetDlgItem(w, id)); };
    const int gap = MulDiv(4, dpi, 96);
    check(r(100).top - r(202).bottom >= gap && r(101).top - r(203).bottom >= gap &&
          r(103).top - r(205).bottom >= gap, "label covers top of input");
    check(r(103).top == r(100).top && r(103).bottom == r(100).bottom &&
          r(103).top == r(101).top && r(103).bottom == r(101).bottom, "search port differs from closed combo");
    check(r(103).right == r(106).right && !(GetWindowLongW(GetDlgItem(w,102),GWL_STYLE)&WS_VISIBLE), "search port placement");
    check(r(103).left-r(101).right <= MulDiv(13,dpi,96), "phantom custom subnet gap");
    check(r(107).right < r(108).left && r(107).top == r(108).top &&
          r(107).bottom == r(108).bottom && r(109).top > r(108).bottom &&
          r(109).left == r(107).left && r(134).right == r(108).right,
          "endpoint occupies a full row above the actions");
    check(r(133).left > r(109).right && r(134).left > r(133).right &&
          std::abs((r(133).left-r(109).right)-(r(134).left-r(133).right))<=1,
          "equal maintenance gaps");
    for (int id : {109,133,134}) {
        const auto button = r(id);
        check(button.top == r(109).top && button.bottom == r(109).bottom &&
              button.right-button.left == r(109).right-r(109).left, "equal horizontal buttons");
        const auto dc = GetDC(GetDlgItem(w,id));
        const auto font = reinterpret_cast<HFONT>(SendDlgItemMessageW(w,id,WM_GETFONT,0,0));
        const auto previous = SelectObject(dc,font);
        const auto name = text(w,id);
        SIZE extent{};
        GetTextExtentPoint32W(dc,name.c_str(),static_cast<int>(name.size()),&extent);
        SelectObject(dc,previous);
        ReleaseDC(GetDlgItem(w,id),dc);
        check(button.right-button.left >= extent.cx+MulDiv(16,dpi,96), "maintenance caption fits");
    }
    checkStatusBar(w, dpi);
    for (int id=140;id<145;++id) {
        check(r(id).left==r(140).left && r(id).right==r(140).right &&
              r(id).left>r(230+id-140).right, "hardware information columns");
        if(id>140) check(r(id).top>r(id-1).bottom, "hardware rows overlap");
    }
    auto first = r(116);
    for (int field=117;field<=120;++field) {
        auto row = r(field);
        check(row.left==first.left && row.right==first.right && row.top>r(field-1).top, "network field grid");
    }
    check(r(122).left==first.left && r(122).right==first.right, "network apply alignment");
    check(std::abs((r(108).right-r(107).left) -
          (first.right-r(208).left))<=2, "unequal connection and settings columns");
    check(r(125).top>r(122).bottom && r(127).top>r(125).bottom &&
          r(125).left==first.left && r(127).left==first.left &&
          r(125).right==r(127).right && r(125).right<r(126).left &&
          r(126).left==r(128).left && r(128).right==first.right, "sampling grid under network");
    check(r(125).top==r(126).top && r(125).bottom==r(126).bottom &&
          r(127).top==r(128).top && r(127).bottom==r(128).bottom &&
          std::abs((r(127).bottom-r(127).top)-(r(125).bottom-r(125).top))<=1, "sampling controls share closed combo height");
    const int pitch = r(117).top-r(116).top;
    check(std::abs(r(141).top-r(140).top-pitch)<=1 && std::abs(r(127).top-r(125).top-pitch)<=1 &&
          r(125).top==r(143).top && r(125).bottom==r(143).bottom &&
          r(127).top==r(144).top && r(127).bottom==r(144).bottom, "shared rows for network, ADC and read-only fields");
    check(ListView_GetCountPerPage(list)>=5 && r(201).top-r(106).bottom>=MulDiv(27,dpi,96), "five rows and section spacing");
    LOGFONTW title{}, body{};
    GetObjectW(reinterpret_cast<HFONT>(SendDlgItemMessageW(w,200,WM_GETFONT,0,0)),sizeof(title),&title);
    GetObjectW(reinterpret_cast<HFONT>(SendDlgItemMessageW(w,202,WM_GETFONT,0,0)),sizeof(body),&body);
    check(std::abs(title.lfHeight)>std::abs(body.lfHeight) && title.lfWeight>=FW_SEMIBOLD &&
          SendDlgItemMessageW(w,200,WM_GETFONT,0,0)==SendDlgItemMessageW(w,201,WM_GETFONT,0,0),
          "section title font");
    auto box = GetDlgItem(w,101);
    SendMessageW(box, CB_SETCURSEL, 2, 0);
    SendMessageW(w, WM_COMMAND, MAKEWPARAM(101,CBN_SELCHANGE), reinterpret_cast<LPARAM>(box));
    check((GetWindowLongW(GetDlgItem(w,102),GWL_STYLE)&WS_VISIBLE) && r(101).right<r(102).left &&
          r(102).right<r(103).left && r(102).top==r(101).top && r(102).bottom==r(101).bottom && r(204).bottom+gap<=r(102).top, "custom subnet row");
    SendMessageW(box, CB_SETCURSEL, 0, 0);
    SendMessageW(w, WM_COMMAND, MAKEWPARAM(101,CBN_SELCHANGE), reinterpret_cast<LPARAM>(box));
    check(!(GetWindowLongW(GetDlgItem(w,102),GWL_STYLE)&WS_VISIBLE), "custom field not hidden");
    wait([&] {
        RECT c{}; GetClientRect(list,&c);
        int total=0;
        for (int i=0;i<4;++i) total+=ListView_GetColumnWidth(list,i);
        return total<=c.right && total>=c.right-2 && !(GetWindowLongW(list,GWL_STYLE)&WS_HSCROLL);
    }, "horizontal list scrollbar or unfilled columns");
    std::cout << "DPI " << dpi << " filter gaps " << r(100).top-r(202).bottom << "/"
              << r(101).top-r(203).bottom << " px, column widths " << r(108).right-r(107).left
              << "/" << first.right-r(208).left << " px\n";
}
// This test runs in its own process and non-interactive window station. Keep all
// keyboard state, focus changes and clipboard writes on its UI thread.
void copyDetails(HWND w) {
    check(OpenClipboard(w), "open test clipboard");
    const bool empty = CountClipboardFormats()==0;
    CloseClipboard();
    check(empty,"non-interactive clipboard is in use");
    BYTE original[256]{}, pressed[256]{};
    check(GetKeyboardState(original), "read test keyboard state");
    std::copy(std::begin(original),std::end(original),std::begin(pressed));
    pressed[VK_CONTROL] |= 0x80;
    for (int id=140; id<145; ++id) {
        const auto field = GetDlgItem(w,id);
        check(GetWindowLongW(field,GWL_STYLE) & ES_READONLY, "hardware value is editable");
        const auto value = std::to_wstring(id);
        SetWindowTextW(field,value.c_str());
        SetFocus(field);
        for (int round=0; round<3; ++round) {
            SendMessageW(field,EM_SETSEL,0,0);
            check(SetKeyboardState(pressed), "set test keyboard state");
            const bool control = (GetKeyState(VK_CONTROL)&0x8000) != 0;
            SendMessageW(field,WM_KEYDOWN,'A',1);
            check(SetKeyboardState(original), "restore test keyboard state");
            DWORD start{},end{};
            SendMessageW(field,EM_GETSEL,reinterpret_cast<WPARAM>(&start),reinterpret_cast<LPARAM>(&end));
            if (GetFocus()!=field || !control || start!=0 || end!=value.size()) {
                std::cerr << "field=" << id << " focus=" << GetDlgCtrlID(GetFocus()) << " ctrl=" << control
                          << " selection=" << start << ".." << end << '\n';
                throw std::runtime_error("Ctrl+A did not select the read-only value");
            }
        }
        SendMessageW(field,WM_COPY,0,0);
        check(OpenClipboard(w), "open isolated test clipboard");
        const auto handle = GetClipboardData(CF_UNICODETEXT);
        const auto data = handle ? static_cast<const wchar_t*>(GlobalLock(handle)) : nullptr;
        const bool matches = data && value == data;
        if (data) GlobalUnlock(handle);
        const auto owner = GetClipboardOwner();
        if (owner == field || owner == w) EmptyClipboard();
        CloseClipboard();
        check(matches,"read-only clipboard value");
    }
}
int clipboardTest() {
    // Windows chooses the logon-specific service station without requiring administrator rights.
    const auto station = CreateWindowStationW(nullptr,0,WINSTA_ALL_ACCESS,nullptr);
    USEROBJECTFLAGS flags{};
    if (!station || !GetUserObjectInformationW(station,UOI_FLAGS,&flags,sizeof(flags),nullptr) ||
        (flags.dwFlags & WSF_VISIBLE) || !SetProcessWindowStation(station)) {
        std::cerr << "Cannot create an isolated window station: " << GetLastError() << '\n';
        return 1;
    }
    const auto name = L"E1682Test-" + std::to_wstring(GetCurrentProcessId());
    const auto desktop = CreateDesktopW(name.c_str(),nullptr,nullptr,0,GENERIC_ALL,nullptr);
    if (!desktop || !SetThreadDesktop(desktop)) {
        std::cerr << "Cannot select test desktop: " << GetLastError() << '\n';
        return 1;
    }
    static bool passed = false;
    const auto run = [](HWND, UINT, UINT_PTR timer, DWORD) {
        const auto window = find(L"E1682ConfigWindow",109);
        if (!window) return;
        KillTimer(nullptr,timer);
        try { copyDetails(window); passed=true; }
        catch (const std::exception& error) { std::cerr << error.what() << '\n'; }
        PostMessageW(window,WM_CLOSE,0,0);
    };
    if (!SetTimer(nullptr,0,40,run)) return 1;
    Winsock winsock;
    AboutActions actions;
    const auto result = runWindow(GetModuleHandleW(nullptr),SW_SHOWNOACTIVATE,false,nullptr,actions);
    // This dedicated test process exits here and releases its station and desktop.
    return passed ? result : 1;
}
void topologyTests() {
    const RECT left{-1600,-280,0,820}, right{0,100,1536,924}, upper{600,-1000,1440,-50};
    const RECT oldAreas[]{left,right,upper}, remaining[]{right,upper};
    const RECT outer{-390,-185,650,540};
    const RECT caption{-355,-176,420,-146};
    const auto origin = windowRecoveryOrigin(outer, caption, oldAreas, remaining, right);
    check(origin && origin->x >= right.left && origin->y >= right.top, "disconnected monitor left no recovery origin");
    auto moved = caption;
    OffsetRect(&moved, origin->x - outer.left, origin->y - outer.top);
    RECT visible{};
    check(IntersectRect(&visible,&moved,&right), "recovered title still inaccessible");
    const RECT straddling{-300,130,360,162};
    check(!windowRecoveryOrigin(outer,straddling,oldAreas,remaining,right), "accessible straddling title was recentered");
    const RECT barelyVisible{-400,119,1,152};
    check(!windowRecoveryOrigin(outer,barelyVisible,oldAreas,remaining,right), "reachable title sliver was recentered");
    const RECT neverVisible{1500,-200,1800,-165};
    check(!windowRecoveryOrigin(outer,neverVisible,oldAreas,remaining,right), "pre-existing offscreen title was recentered");
    check(!windowRecoveryOrigin(outer,caption,oldAreas,oldAreas,right), "unchanged display geometry recovered a window");
    const RECT oversized{-1600,-200,1000,1100};
    const RECT small{40,50,600,360};
    const RECT reduced[]{small};
    const RECT oversizedCaption{-1560,-191,850,-161};
    const auto oversizedOrigin = windowRecoveryOrigin(oversized,oversizedCaption,oldAreas,reduced,small);
    check(oversizedOrigin && oversizedOrigin->x == small.left && oversizedOrigin->y == small.top,
          "oversized window could not recover onto a small display");
    auto oversizedMoved = oversizedCaption;
    OffsetRect(&oversizedMoved, oversizedOrigin->x - oversized.left, oversizedOrigin->y - oversized.top);
    check(IntersectRect(&visible,&oversizedMoved,&small), "oversized recovery left the title unreachable");
}
void movementTests(HWND w, int dpi) {
    const auto initial = bounds(w);
    MONITORINFO monitor{};
    monitor.cbSize = sizeof(monitor);
    check(GetMonitorInfoW(MonitorFromWindow(w,MONITOR_DEFAULTTONEAREST),&monitor), "test monitor unavailable");
    const auto area = monitor.rcWork;
    const LONG width = initial.right - initial.left, height = initial.bottom - initial.top;
    const auto place = [&](LONG x, LONG y) {
        check(SetWindowPos(w,nullptr,x,y,0,0,SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE), "move request failed");
        const RECT expected{x,y,x+width,y+height};
        const auto actual = bounds(w);
        check(EqualRect(&expected,&actual), "ordinary movement was clamped");
    };
    const LONG x = area.left + (area.right - area.left - width) / 2;
    const LONG y = area.top + (area.bottom - area.top - height) / 2;
    SendMessageW(w,WM_ENTERSIZEMOVE,0,0);
    place(x, area.top-22);
    place(x, area.bottom-height+23);
    const auto outside = bounds(w);
    SendMessageW(w,WM_EXITSIZEMOVE,0,0);
    SendMessageW(w,WM_DISPLAYCHANGE,32,0);
    SendMessageW(w,WM_SETTINGCHANGE,SPI_SETWORKAREA,0);
    std::this_thread::sleep_for(80ms);
    const auto settled = bounds(w);
    check(EqualRect(&outside,&settled), "unchanged display event or drag end moved the window");
    place(initial.left,initial.top);

    // Begin a preview, inject a mixed-DPI suggestion beyond the normal work area, then release.
    SendMessageW(w,WM_ENTERSIZEMOVE,0,0);
    SetWindowPos(w,nullptr,0,0,width-23,height-17,SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE);
    const auto region = CreateRectRgn(0,0,0,0);
    check(region != nullptr, "create preview inspection region");
    constexpr int maskedIds[]{101, 106, 107, 109, 112};
    for (int id : maskedIds)
        check(GetWindowRgn(GetDlgItem(w,id),region) == NULLREGION, "resize preview did not mask native child");
    RECT suggested{x,area.top-24,x+width+12,area.top-24+height+8};
    const auto mixed = dpi == 144 ? 96 : 144;
    SendMessageW(w,WM_DPICHANGED,MAKELONG(mixed,mixed),reinterpret_cast<LPARAM>(&suggested));
    const auto dpiResult = bounds(w);
    check(EqualRect(&suggested,&dpiResult), "DPI suggestion was clamped to a display");
    for (int id : maskedIds)
        check(GetWindowRgn(GetDlgItem(w,id),region) == NULLREGION, "DPI switch exposed sizing preview native child");
    SendMessageW(w,WM_EXITSIZEMOVE,0,0);
    for (int id : maskedIds)
        check(GetWindowRgn(GetDlgItem(w,id),region) != NULLREGION, "DPI preview did not restore the native child");
    checkStatusBar(w,mixed);
    DeleteObject(region);
    SendMessageW(w,WM_DPICHANGED,MAKELONG(dpi,dpi),reinterpret_cast<LPARAM>(&initial));
}

void viewportTests(HWND w) {
    MONITORINFO monitor{};
    monitor.cbSize = sizeof(monitor);
    GetMonitorInfoW(MonitorFromWindow(w, MONITOR_DEFAULTTONEAREST), &monitor);
    for (const auto screen : {SIZE{1280, 720}, SIZE{1920, 1080}}) {
        // Reserve a taskbar and also exercise a secondary monitor with a negative origin.
        const RECT work{-screen.cx, 40, 0, screen.cy};
        for (const int dpi : {96, 120, 144}) {
            RECT proposed{0, 0, MulDiv(896, dpi, 96), MulDiv(660, dpi, 96)};
            const auto centered = centerWindowInWorkArea(proposed, work);
            check(centered.left >= work.left && centered.top >= work.top && centered.right <= work.right &&
                  centered.bottom <= work.bottom, "small-screen work area containment");
            check(std::abs(centered.left + centered.right - work.left - work.right) <= 1 &&
                  std::abs(centered.top + centered.bottom - work.top - work.bottom) <= 1, "startup screen centering");
            RECT actual{monitor.rcWork.left, monitor.rcWork.top,
                        monitor.rcWork.left + centered.right - centered.left,
                        monitor.rcWork.top + centered.bottom - centered.top};
            SendMessageW(w, WM_DPICHANGED, MAKELONG(dpi,dpi), reinterpret_cast<LPARAM>(&actual));
            for (int language : {500,501}) {
                SendMessageW(w, WM_COMMAND, language, 0);
                SendMessageW(w, WM_VSCROLL, SB_BOTTOM, 0);
                SendMessageW(w, WM_HSCROLL, SB_RIGHT, 0);
                RECT client{}; GetClientRect(w, &client);
                MapWindowPoints(w, nullptr, reinterpret_cast<POINT*>(&client), 2);
                checkStatusBar(w, dpi);
                const auto bottom = bounds(GetDlgItem(w,128));
                check(bottom.bottom <= bounds(GetDlgItem(w,112)).top && bottom.right <= client.right, "bottom controls inaccessible");
                SendMessageW(w, WM_VSCROLL, SB_TOP, 0);
                SendMessageW(w, WM_HSCROLL, SB_LEFT, 0);
                auto top = bounds(GetDlgItem(w,100));
                check(top.top >= client.top && top.left >= client.left, "top controls inaccessible");
                SetDlgItemTextW(w,107,L"192.168.0.022");
                SendMessageW(w, WM_MOUSEWHEEL, MAKEWPARAM(0,-WHEEL_DELTA), 0);
                check(text(w,107)==L"192.168.0.022", "scrolling overwrote input");
                SendMessageW(w, WM_VSCROLL, SB_TOP, 0);
                RedrawWindow(w,nullptr,nullptr,RDW_UPDATENOW|RDW_ALLCHILDREN|RDW_INVALIDATE|RDW_ERASE);
                if (screenshots) saveWindow(w,L"viewport-"+std::to_wstring(screen.cx)+L"-"+
                    std::to_wstring(dpi)+(language==500?L"-zh":L"-en"));
            }
        }
    }
    // A small viewport must expose both scrollbars; keyboard focus reveals offscreen fields.
    RECT small{monitor.rcWork.left, monitor.rcWork.top, monitor.rcWork.left+620, monitor.rcWork.top+460};
    SendMessageW(w, WM_DPICHANGED, MAKELONG(144,144), reinterpret_cast<LPARAM>(&small));
    check((GetWindowLongW(w,GWL_STYLE)&(WS_HSCROLL|WS_VSCROLL))==(WS_HSCROLL|WS_VSCROLL), "small viewport scrollbar axes");
    ShowWindow(w, SW_SHOWNOACTIVATE);
    const DWORD ui = GetWindowThreadProcessId(w,nullptr);
    check(AttachThreadInput(GetCurrentThreadId(),ui,TRUE), "attach keyboard test thread");
    SetFocus(GetDlgItem(w,108));
    PostMessageW(GetDlgItem(w,108),WM_KEYDOWN,VK_TAB,1);
    wait([&] {
        GUITHREADINFO info{}; info.cbSize=sizeof(info);
        GetGUIThreadInfo(ui,&info);
        RECT client{}; GetClientRect(w,&client); MapWindowPoints(w,nullptr,reinterpret_cast<POINT*>(&client),2);
        const auto r=bounds(GetDlgItem(w,109));
        return info.hwndFocus==GetDlgItem(w,109) && r.left>=client.left && r.right<=client.right &&
               r.top>=client.top && r.bottom<=bounds(GetDlgItem(w,112)).top;
    }, "Tab focus was not scrolled into view");
    AttachThreadInput(GetCurrentThreadId(),ui,FALSE);
    SendMessageW(w,WM_VSCROLL,SB_TOP,0);
    SendMessageW(w,WM_HSCROLL,SB_LEFT,0);
    SetDlgItemTextW(w,107,L"192.168.1.250");
}
void checkComboPopup(HWND combo, int rows) {
    const auto selection = SendMessageW(combo, CB_GETCURSEL, 0, 0);
    const bool wasEnabled = IsWindowEnabled(combo) != FALSE;
    if (!wasEnabled) EnableWindow(combo, TRUE);
    SendMessageW(combo, CB_SHOWDROPDOWN, TRUE, 0);
    COMBOBOXINFO info{};
    info.cbSize = sizeof(info);
    const bool opened = GetComboBoxInfo(combo, &info) && IsWindowVisible(info.hwndList);
    const auto popup = bounds(info.hwndList);
    const auto rowHeight = SendMessageW(combo, CB_GETITEMHEIGHT, 0, 0);
    SendMessageW(combo, CB_SHOWDROPDOWN, FALSE, 0);
    if (!wasEnabled) EnableWindow(combo, FALSE);
    check(opened && rowHeight > 0 && popup.bottom - popup.top >= rows * rowHeight,
          "combo popup lost rows after resizing");
    check(SendMessageW(combo, CB_GETCURSEL, 0, 0) == selection, "resize changed combo selection");
}
void resizeSweep(HWND w, HWND list, int dpi) {
    const auto original = bounds(w);
    const auto resize = [&](int width, int height) {
        SetWindowPos(w, nullptr, 0, 0, MulDiv(width, dpi, 96), MulDiv(height, dpi, 96),
                     SWP_NOMOVE | SWP_NOACTIVATE | SWP_NOZORDER);
    };
    SetDlgItemTextW(w,107,L"192.168.0.022");
    const DWORD uiThread = GetWindowThreadProcessId(w, nullptr);
    const bool wasVisible = IsWindowVisible(w) != FALSE;
    if (!wasVisible) ShowWindow(w, SW_SHOWNOACTIVATE);
    check(AttachThreadInput(GetCurrentThreadId(), uiThread, TRUE), "attach resize focus check");
    SetFocus(GetDlgItem(w, 107));
    const bool focusInitiallySet = GetFocus() == GetDlgItem(w, 107);
    AttachThreadInput(GetCurrentThreadId(), uiThread, FALSE);
    SendDlgItemMessageW(w,107,EM_SETSEL,0,3);

    constexpr int watched[]{100, 101, 106, 107, 109, 112, 125};
    RECT starting[std::size(watched)]{};
    const auto region = CreateRectRgn(0, 0, 0, 0);
    check(region != nullptr, "could not inspect preview clipping");
    for (unsigned i = 0; i < std::size(watched); ++i) starting[i] = bounds(GetDlgItem(w,watched[i]));
    const auto columnsFit = [&] {
        RECT client{};
        GetClientRect(list, &client);
        int total = 0;
        for (int i = 0; i < 4; ++i) total += ListView_GetColumnWidth(list,i);
        return total == std::max<LONG>(0, client.right - 1) && !(GetWindowLongW(list,GWL_STYLE) & WS_HSCROLL);
    };
    SendMessageW(w, WM_ENTERSIZEMOVE, 0, 0);
    for (const auto size : {SIZE{700,540}, SIZE{850,590}, SIZE{960,720}, SIZE{810,560}, SIZE{640,450}, SIZE{970,730}}) {
        resize(size.cx, size.cy);
        for (unsigned i = 0; i < std::size(watched); ++i) {
            const auto child = GetDlgItem(w,watched[i]);
            const auto actual = bounds(child);
            check(actual.right - actual.left == starting[i].right - starting[i].left &&
                  actual.bottom - actual.top == starting[i].bottom - starting[i].top &&
                  GetWindowRgn(child,region) == NULLREGION,
                  "native child moved or exposed during single-buffered sizing");
        }
        RECT client{};
        GetClientRect(w, &client);
        check(client.right > 0 && client.bottom > 0, "preview client area");
        HDC screenDC = GetDC(nullptr);
        HDC memDC = CreateCompatibleDC(screenDC);
        BITMAPINFO info{};
        info.bmiHeader = {sizeof(BITMAPINFOHEADER), client.right, -client.bottom, 1, 32, BI_RGB};
        void* surface{};
        HBITMAP bmp = CreateDIBSection(screenDC,&info,DIB_RGB_COLORS,&surface,nullptr,0);
        check(memDC && bmp && surface, "preview verify surface");
        HGDIOBJ old = SelectObject(memDC, bmp);
        check(PrintWindow(w, memDC, PW_CLIENTONLY) != FALSE, "PrintWindow preview render");
        GdiFlush();
        // PrintWindow can succeed for a blank frame. Inspect both ends of the actual preview.
        const auto* pixels = static_cast<const DWORD*>(surface);
        const auto count = [&](int top, int bottom, auto matches) {
            return std::count_if(pixels + top * client.right, pixels + bottom * client.right, matches);
        };
        const auto dark = [](DWORD p) {return (p & 0xff) < 150 && ((p >> 8) & 0xff) < 150 && ((p >> 16) & 0xff) < 150;};
        check(count(0,MulDiv(100,dpi,96),dark) > 60 &&
              count(client.bottom-MulDiv(19,dpi,96),client.bottom,dark) > 10, "blank preview controls or status");
        if (focusInitiallySet && size.cx == 960) {
            const auto c = GetSysColor(COLOR_HIGHLIGHT);
            const auto highlight = RGB(GetBValue(c),GetGValue(c),GetRValue(c));
            check(count(client.bottom/3,client.bottom,[&](DWORD p) {return (p & 0xffffff) == highlight;}) > 40,
                  "missing selection in focused edit preview");
        }
        SelectObject(memDC, old);
        DeleteObject(bmp);
        DeleteDC(memDC);
        ReleaseDC(nullptr, screenDC);
        if (screenshots && size.cx == 960 && size.cy == 720) {
            const bool en = text(w,109) == L"Connect";
            saveWindow(w, L"preview-" + std::to_wstring(dpi) + (en ? L"-en" : L"-zh"));
        }
    }
    SendMessageW(w, WM_EXITSIZEMOVE, 0, 0);
    for (int id : watched)
        check(GetWindowRgn(GetDlgItem(w,id),region) != NULLREGION, "native child still clipped after sizing");
    check(SendDlgItemMessageW(w,107,EM_GETSEL,0,0) == MAKELONG(0,3), "selection lost on release");
    // A missing drawing target must restore all children immediately, even before the gesture ends.
    SendMessageW(w,WM_ENTERSIZEMOVE,0,0);
    resize(940,715);
    check(GetWindowRgn(GetDlgItem(w,107),region) == NULLREGION,"could not enter second preview");
    SendMessageW(w,WM_PRINTCLIENT,0,PRF_CLIENT);
    resize(970,730);
    for (int id : watched)
        check(GetWindowRgn(GetDlgItem(w,id),region) != NULLREGION, "preview failure left native control clipped");
    SendMessageW(w,WM_EXITSIZEMOVE,0,0);
    DeleteObject(region);
    checkStatusBar(w, dpi);
    const auto running = bounds(GetDlgItem(w,130)), idle = bounds(GetDlgItem(w,136));
    check(!IsRectEmpty(&running) && EqualRect(&running,&idle), "both progress bars follow the final resize");
    wait(columnsFit, "final list columns after sizing release");
    if (focusInitiallySet) {
        check(AttachThreadInput(GetCurrentThreadId(), uiThread, TRUE), "reattach resize focus check");
        check(GetFocus() == GetDlgItem(w, 107), "focus lost across single-buffered resize");
        AttachThreadInput(GetCurrentThreadId(), uiThread, FALSE);
    }
    if (!wasVisible) ShowWindow(w, SW_HIDE);

    ShowWindow(w, SW_MAXIMIZE);
    wait([&] { return IsZoomed(w) != FALSE; }, "maximize during resize sweep");
    checkStatusBar(w, dpi);
    ShowWindow(w, SW_RESTORE);
    wait([&] { return !IsZoomed(w) && !IsIconic(w); }, "restore during resize sweep");
    SetWindowPos(w, nullptr, original.left, original.top, original.right - original.left, original.bottom - original.top,
                 SWP_NOACTIVATE | SWP_NOZORDER);
    SendMessageW(w, WM_HSCROLL, SB_LEFT, 0);
    SendMessageW(w, WM_VSCROLL, SB_TOP, 0);
    wait(columnsFit, "final list columns after resize");
    check(text(w,107)==L"192.168.0.022", "resize and maximize overwrote pending text");
    checkComboPopup(GetDlgItem(w,101), 3);
    checkComboPopup(GetDlgItem(w,125), 2);
    SetDlgItemTextW(w,107,L"192.168.1.250");
    std::this_thread::sleep_for(180ms);
}

void checkDialogButtons(HWND dialog, int dpi, std::initializer_list<int> ids);
void exercise(HWND w, bool subnetVisualOnly) {
    check(text(w,109)==L"连接" && GetMenuItemCount(GetMenu(w))==3, "Chinese startup and native menu");
    check(GetMenuItemCount(GetSubMenu(GetMenu(w), 0)) == 2, "settings menu items");
    for (int id : {103, 108, 117})
        check((GetWindowLongW(GetDlgItem(w, id), GWL_STYLE) & ES_NUMBER) != 0, "numeric port style");
    checkIcons(w);
    const auto startup = bounds(w);
    MONITORINFO startupMonitor{}; startupMonitor.cbSize=sizeof(startupMonitor);
    GetMonitorInfoW(MonitorFromWindow(w,MONITOR_DEFAULTTONEAREST), &startupMonitor);
    check(std::abs(startup.left+startup.right-startupMonitor.rcWork.left-startupMonitor.rcWork.right)<=1 &&
          std::abs(startup.top+startup.bottom-startupMonitor.rcWork.top-startupMonitor.rcWork.bottom)<=1, "initial window center");
    check(startup.left >= startupMonitor.rcWork.left && startup.top >= startupMonitor.rcWork.top &&
          startup.right <= startupMonitor.rcWork.right && startup.bottom <= startupMonitor.rcWork.bottom,
          "startup outside cursor monitor work area");
    topologyTests();
    movementTests(w,GetDpiForWindow(w));
    HWND list = GetDlgItem(w,106);
    for (int i = 0; i < 22; ++i) {
        LVITEMW row{}; row.mask = LVIF_TEXT; row.iItem = i; row.pszText = const_cast<wchar_t*>(L"test");
        ListView_InsertItem(list,&row);
    }
    for (int dpi : {96,120,144}) {
        POINT cursor{};
        GetCursorPos(&cursor);
        const int top=cursor.y>=15 && cursor.y<220 ? 230 : 15;
        RECT r{15,top,15+MulDiv(925,dpi,96),top+MulDiv(655,dpi,96)};
        SendMessageW(w, WM_DPICHANGED, MAKELONG(dpi,dpi), reinterpret_cast<LPARAM>(&r));
        for (int language : {500,501}) {
            SendMessageW(w,WM_COMMAND,language,0);
            checkLayout(w,list,dpi);
            checkStatusUpdates(w,language==501);
            resizeSweep(w,list,dpi);
            {
                const auto suffix = std::to_wstring(dpi) + (language==500 ? L"-zh" : L"-en");
                RedrawWindow(w,nullptr,nullptr,RDW_UPDATENOW|RDW_ALLCHILDREN|RDW_INVALIDATE);
                if (screenshots) {
                    checkUncovered(w,suffix);
                    checkSubnetBorder(w,dpi,language==501);
                }
                command(w,503);
                HWND about{};
                wait([&]{return (about=find(L"#32770",IDC_ABOUT_LINKS)) && !text(about,IDC_VERSION).empty();},"About DPI");
                check(text(about,IDC_VERSION) == (language==500 ? L"版本 " E1682_VERSION_W : L"Version " E1682_VERSION_W),
                      "About version differs from the build");
                scaleDialog(about,dpi);
                RECT client{}, links=bounds(GetDlgItem(about,IDC_ABOUT_LINKS));
                GetClientRect(about,&client);
                MapWindowPoints(about,nullptr,reinterpret_cast<POINT*>(&client),2);
                check(std::abs(links.left+links.right-client.left-client.right)<=2,"About links off center");
                checkDialogButtons(about,dpi,{IDOK});
                saveWindow(about,L"about-"+suffix);
                command(about,IDOK);
                wait([&]{return !IsWindow(about);},"close scaled About");
            }
            check((GetWindowLongW(list,GWL_STYLE)&WS_VSCROLL)!=0,"vertical overflow not exercised");
            for (int id = 140; id < 145; ++id) {
                const auto field=GetDlgItem(w,id);
                check((GetWindowLongW(field,GWL_STYLE)&(WS_VISIBLE|ES_READONLY))==(WS_VISIBLE|ES_READONLY),
                      "device details not visible or read-only");
                check(text(w,id)==L"—", "offline identity placeholder");
                SendMessageW(field, WM_CHAR, 'x', 1);
                SendMessageW(field, WM_PASTE, 0, 0);
                check(text(w,id)==L"—", "read-only field accepted user edit");
            }
        }
    }
    if (subnetVisualOnly) return;
    viewportTests(w);
    check(!(GetWindowLongW(GetDlgItem(w,130),GWL_STYLE)&WS_VISIBLE) &&
           (GetWindowLongW(GetDlgItem(w,136),GWL_STYLE)&WS_VISIBLE), "idle progress has no active animation");
    check(lookups==0 && opens==0,"startup triggered network or browser");
    command(w,503);
    HWND dialog{};
    wait([&]{return (dialog=find(L"#32770",IDC_ABOUT_LINKS))!=nullptr && !text(dialog,IDC_VERSION).empty();},"about dialog");
    checkCentered(w, dialog);
    checkIcons(dialog);
    std::this_thread::sleep_for(170ms);
    check(lookups==0 && opens==0,"opening About triggered network or browser");
    unsigned attempts=0;
    for (auto state:{UpdateState::current,UpdateState::ahead,UpdateState::failed,UpdateState::newer}) {
        response=state;
        const unsigned expected=++attempts;
        activateLink(dialog,1);
        wait([&]{return lookups==expected && text(dialog,IDC_DIALOG_STATUS)!=L"Checking…";},"explicit keyboard update check");
        const auto status=text(dialog,IDC_DIALOG_STATUS);
        if (state==UpdateState::current) check(status.find(L"latest version")!=status.npos,"current status");
        if (state==UpdateState::ahead) check(status.find(L"newer than")!=status.npos,"local version ahead");
        if (state==UpdateState::failed) check(status.find(L"failed")!=status.npos,"offline error and retry");
        check(opens==(state==UpdateState::newer ? 1u:0u), "release browser trigger");
    }
    { std::scoped_lock lock(urlMutex); check(openedUrl==std::wstring(repositoryUrl)+L"/releases/tag/v99.0.0","exact release URL"); }
    activateLink(dialog,0);
    wait([&]{return opens==2;},"keyboard repository link");
    { std::scoped_lock lock(urlMutex); check(openedUrl==repositoryUrl,"repository URL"); }
    command(dialog,IDOK);
    wait([&]{return !IsWindow(dialog);},"close About");
    SendMessageW(w, WM_COMMAND, 504, 0);
    check(SendDlgItemMessageW(w, 100, CB_GETCOUNT, 0, 0) >= 0, "adapter refresh");
    SetWindowTextW(GetDlgItem(w, 107), L"bad-ip");
    SendMessageW(w, WM_COMMAND, 109, 0);
    wchar_t error[1024]{};
    SendDlgItemMessageW(w,112,SB_GETTEXTW,1,reinterpret_cast<LPARAM>(error));
    check(std::wstring_view(error).find(L"IPv4") != std::wstring_view::npos, "invalid host error status");
    SetWindowTextW(GetDlgItem(w, 107), L"192.168.1.250");
}
void checkDialogButtons(HWND dialog, int dpi, std::initializer_list<int> ids) {
    HDC dc = GetDC(dialog);
    const auto font = reinterpret_cast<HFONT>(SendDlgItemMessageW(dialog, IDOK, WM_GETFONT, 0, 0));
    const auto previous = SelectObject(dc, font);
    LOGFONTW actual{};
    GetObjectW(font, sizeof(actual), &actual);
    const auto expected = messageFont(dpi);
    check(actual.lfHeight == expected.lfHeight && std::wstring_view(actual.lfFaceName) == expected.lfFaceName,
          "dialog button must use main window font");
    TEXTMETRICW tm{};
    GetTextMetricsW(dc, &tm);
    const int expectedHeight = MulDiv(controlHeight((tm.tmHeight * 96 + dpi - 1) / dpi), dpi, 96);
    RECT client{};
    GetClientRect(dialog, &client);
    MapWindowPoints(dialog, nullptr, reinterpret_cast<POINT*>(&client), 2);
    LONG right = client.left;
    for (int id : ids) {
        const auto label = text(dialog, id);
        SIZE extent{};
        GetTextExtentPoint32W(dc, label.data(), static_cast<int>(label.size()), &extent);
        const auto button = bounds(GetDlgItem(dialog,id));
        check(button.bottom-button.top == expectedHeight && button.right-button.left >= extent.cx+MulDiv(23,dpi,96),
              "dialog button height or label padding");
        check(button.left >= right && button.right <= client.right && button.bottom <= client.bottom, "dialog button overlap or clipping");
        right = button.right;
    }
    SelectObject(dc, previous);
    ReleaseDC(dialog, dc);
}

void exerciseScan(HWND owner, bool english = false, int dpi = 0) {
    ScanSettings settings{48, 14};
    std::atomic<bool> passed{};
    std::jthread tester([&] {
        HWND dlg{};
        try {
            wait([&]{ return (dlg = find(L"#32770", IDC_WORKERS)) && !text(dlg, IDC_RECOMMENDED).empty(); }, "scan startup");
            checkIcons(dlg);
            checkCentered(owner, dlg);
            if (dpi) scaleDialog(dlg,dpi);
            checkDialogButtons(dlg,dpi ? dpi : GetDpiForWindow(dlg),{IDC_RECOMMENDED,IDOK,IDCANCEL});
            if (screenshots) saveWindow(dlg, L"scan-"+std::to_wstring(dpi)+(english?L"-en":L"-zh"));
            SetDlgItemTextW(dlg, IDC_WORKERS, L"0");
            SendDlgItemMessageW(dlg, IDOK, BM_CLICK, 0, 0);
            wait([&]{ return !text(dlg, IDC_DIALOG_STATUS).empty(); }, "scan validation error");
            SetDlgItemTextW(dlg, IDC_WORKERS, L"32");
            wait([&]{ return text(dlg, IDC_DIALOG_STATUS).empty(); }, "scan status cleared on edit");
            SendDlgItemMessageW(dlg, IDC_RECOMMENDED, BM_CLICK, 0, 0);
            check(text(dlg, IDC_WORKERS) == L"48" && text(dlg, IDC_INTERVAL) == L"14", "scan recommended values");
            SetDlgItemTextW(dlg, IDC_WORKERS, L"24");
            SetDlgItemTextW(dlg, IDC_INTERVAL, L"30");
            passed = true;
        } catch (const std::exception& e) { std::cerr << e.what() << '\n'; }
        if (dlg) command(dlg, passed ? IDOK : IDCANCEL);
    });
    const bool ok = scanDialog(owner, english, settings);
    tester.join();
    check(passed && ok && settings.concurrency == 24 && settings.intervalMs == 30, "scan dialog save");
}
enum class RestoreExit { close, escape, apply };
void exerciseRestore(HWND owner, bool english, RestoreExit exit, int dpi = 0) {
    std::atomic<bool> passed{};
    std::jthread tester([&]{
        HWND dlg{};
        try {
            wait([&]{ return (dlg=find(L"#32770",IDC_SELECT_ALL)) && !text(dlg,IDC_SELECT_ALL).empty(); },"restore startup");
            checkIcons(dlg);
            checkCentered(owner,dlg);
            if (dpi) {
                scaleDialog(dlg,dpi);
                saveWindow(dlg,L"restore-"+std::to_wstring(dpi)+(english ? L"-en":L"-zh"));
            }
            auto selected=[&]{
                unsigned bits=0;
                for (int i=0;i<7;++i) if (IsDlgButtonChecked(dlg,IDC_FIRST_FIELD+i)==BST_CHECKED) bits |= 1u<<i;
                return bits;
            };
            check(selected()==0 && !IsWindowEnabled(GetDlgItem(dlg,IDOK)), "restore initial selection");
            long pitch = 0;
            constexpr int targets[]{640,641,642,643,IDC_MAC_TARGET,IDC_RANGE_TARGET,646};
            for(int i=0;i<7;++i){
                auto c=bounds(GetDlgItem(dlg,IDC_FIRST_FIELD+i)), v=bounds(GetDlgItem(dlg,targets[i]));
                if (std::abs(c.top-v.top)>1 || std::abs(c.bottom-v.bottom)>1 || v.left<=c.right) {
                    std::cerr<<"row "<<i<<" dpi "<<dpi<<" checkbox "<<c.left<<","<<c.top<<","<<c.right<<","<<c.bottom
                             <<" target "<<v.left<<","<<v.top<<","<<v.right<<","<<v.bottom<<'\n';
                    check(false,"restore columns");
                }
                if(i){
                    long delta=c.top-bounds(GetDlgItem(dlg,IDC_FIRST_FIELD+i-1)).top;
                    if(i>1) check(std::abs(delta-pitch)<=1,"restore row spacing");
                    pitch=delta;
                }
            }
            auto click=[&](int id){SendDlgItemMessageW(dlg,id,BM_CLICK,0,0);};
            click(IDC_FIRST_FIELD+4);
            check(selected()==16 && IsWindowEnabled(GetDlgItem(dlg,IDOK)) &&
                  text(dlg,IDOK)==(english?L"Restore selected (1)":L"恢复所选 (1)"),"single restore");
            click(IDC_SELECT_ALL);
            const auto layoutDpi = dpi ? dpi : GetDpiForWindow(dlg);
            checkDialogButtons(dlg,layoutDpi,{IDC_SELECT_ALL,IDOK});
            const auto selectAll = bounds(GetDlgItem(dlg,IDC_SELECT_ALL));
            const auto restore = bounds(GetDlgItem(dlg,IDOK));
            const int gap = MulDiv(8,layoutDpi,96);
            check(!GetDlgItem(dlg,IDCANCEL) &&
                  selectAll.left == bounds(GetDlgItem(dlg,IDC_FIRST_FIELD)).left &&
                  restore.right == bounds(GetDlgItem(dlg,targets[0])).right &&
                  restore.right-restore.left == selectAll.right-selectAll.left &&
                  restore.top == selectAll.top && restore.bottom == selectAll.bottom &&
                  restore.left-selectAll.right >= gap && restore.left-selectAll.right <= gap+1,
                  "equal restore buttons span the list");
            check(selected()==127 && text(dlg,IDC_SELECT_ALL)==(english?L"Clear all":L"取消全选") &&
                  text(dlg,IDOK)==(english?L"Restore selected (7)":L"恢复所选 (7)"),"partial to all");
            click(IDC_SELECT_ALL);
            check(selected()==0 && !IsWindowEnabled(GetDlgItem(dlg,IDOK)) &&
                  text(dlg,IDOK)==(english?L"Restore selected":L"恢复所选"),"all to none");
            click(IDC_SELECT_ALL);
            check(selected()==127, "restore selection before closing");
            if (exit == RestoreExit::apply) click(IDOK);
            else if (exit == RestoreExit::close) PostMessageW(dlg, WM_SYSCOMMAND, SC_CLOSE, 0);
            else {
                const auto field = GetDlgItem(dlg,IDC_FIRST_FIELD);
                SendMessageW(dlg, WM_NEXTDLGCTL, reinterpret_cast<WPARAM>(field), TRUE);
                PostMessageW(field, WM_KEYDOWN, VK_ESCAPE, 1);
                PostMessageW(field, WM_KEYUP, VK_ESCAPE, 0xc0000001);
            }
            wait([&]{ return !IsWindow(dlg); }, "restore dialog did not close");
            passed=true;
        } catch(const std::exception& e) {std::cerr<<e.what()<<'\n';}
        if(dlg && !passed) PostMessageW(dlg,WM_CLOSE,0,0);
    });
    const auto result=restoreDialog(owner,english);
    tester.join();
    check(passed && result==(exit==RestoreExit::apply ? 127 : 0),"restore result or cancellation");
}

}
int main(int argc, char** argv) {
    if (argc == 2 && std::string_view(argv[1]) == "--clipboard") return clipboardTest();
    const bool subnetVisualOnly = argc == 2 && std::string_view(argv[1]) == "--subnet-visual";
    if (subnetVisualOnly && (!screenshots || !*screenshots)) {
        std::cerr << "Set E1682_SCREENSHOTS to record subnet border samples\n";
        return 1;
    }
    Winsock winsock;
    AboutActions actions;
    actions.check=[] {
        ++lookups;
        std::this_thread::sleep_for(40ms);
        return UpdateResult{response.load(),L"v99.0.0"};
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
            exercise(w,subnetVisualOnly);
            passed=true;
        } catch (const std::exception& e) { std::cerr<<e.what()<<'\n'; }
        if (auto dialog=find(L"#32770")) command(dialog,IDCANCEL);
        if (w) PostMessageW(w,WM_CLOSE,0,0);
    });
    const auto result=runWindow(GetModuleHandleW(nullptr),screenshots ? SW_SHOWNOACTIVATE : SW_HIDE,false,nullptr,actions);
    tester.join();
    if (passed && subnetVisualOnly) {
        std::cout << "Custom subnet borders passed in six localized DPI layouts\n";
        return result;
    }
    if (passed) try {
        resources();
        HWND owner=CreateWindowExW(0,L"STATIC",L"",WS_OVERLAPPEDWINDOW,100,100,760,500,nullptr,nullptr,GetModuleHandleW(nullptr),nullptr);
        check(owner!=nullptr,"restore fixture window");
        exerciseScan(owner);
        exerciseRestore(owner,false,RestoreExit::close);
        MONITORINFO info{};
        info.cbSize=sizeof(info);
        GetMonitorInfoW(MonitorFromWindow(owner,MONITOR_DEFAULTTONEAREST),&info);
        SetWindowPos(owner,nullptr,info.rcWork.right-50,info.rcWork.bottom-50,300,170,SWP_NOZORDER|SWP_NOACTIVATE);
        exerciseRestore(owner,true,RestoreExit::apply);
        exerciseRestore(owner,true,RestoreExit::escape);
        if (screenshots) {
            // Exercise the owner monitor that Windows chose for each physical display.
            std::vector<RECT> workAreas;
            EnumDisplayMonitors(nullptr,nullptr,[](HMONITOR m,HDC,LPRECT,LPARAM arg)->BOOL {
                MONITORINFO monitor{};
                monitor.cbSize=sizeof(monitor);
                if (GetMonitorInfoW(m,&monitor))
                    reinterpret_cast<std::vector<RECT>*>(arg)->push_back(monitor.rcWork);
                return TRUE;
            },reinterpret_cast<LPARAM>(&workAreas));
            for(const auto& work:workAreas) {
                SetWindowPos(owner,nullptr,work.left-70,work.top+40,340,180,SWP_NOZORDER|SWP_NOACTIVATE);
                exerciseRestore(owner,false,RestoreExit::close);
            }
            SetWindowPos(owner,nullptr,info.rcWork.left+100,info.rcWork.top+90,800,550,SWP_NOZORDER|SWP_NOACTIVATE);
            for (auto dpi : {96,120,144}) {
                for (auto en : {false,true}) {
                    exerciseRestore(owner,en,RestoreExit::close,dpi);
                    exerciseScan(owner,en,dpi);
                }
            }
        }
        DestroyWindow(owner);
        std::cout<<"Six localized layouts, nine icon images, centered dialogs, seven-field selection and manual update transitions passed\n";
    } catch(const std::exception& e){std::cerr<<e.what()<<'\n';return 1;}
    return passed ? result : 1;
}
