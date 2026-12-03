#include "window.hpp"
#include "appearance.hpp"

#include <commctrl.h>
#include <uxtheme.h>
#include <vssym32.h>
#include <algorithm>
#include <cwchar>
#include <memory>
#include <set>
#include <tuple>

namespace {
using namespace e1682;
constexpr UINT changed = WM_APP + 1;
constexpr wchar_t windowClass[] = L"E1682ConfigWindow";
enum Control {
    adapter = 100, scope, subnet, searchPort, search, results = 106,
    host, port, connect, statusBar = 112,
    newIp = 116, newPort, gateway, mask, mac, networkApply = 122, range = 125, rangeApply, rate, rateApply,
    progressBar = 130, progressText, restart = 133, restore, progressStill = 136,
    firstDetail = 140,
    searchTitle = 200, configTitle, adapterLabel, scopeLabel, cidrLabel, searchPortLabel,
    hostLabel, portLabel, firstNetworkLabel, rangeLabel = firstNetworkLabel + 5, rateLabel,
    firstDetailLabel = 230,
    chinese = 500, english, searchSettings, about, refreshAdapters
};
constexpr UINT_PTR restartCueTimer = 1;
constexpr UINT fitColumns = WM_APP + 2;
constexpr UINT revealFocus = WM_APP + 3;
constexpr UINT checkDisplayAreas = WM_APP + 4;
constexpr int baseWidth = 880, baseHeight = 568;
constexpr int edge = 12, inset = 15, gap = 12, sectionGap = 18, titleTop = 6;
constexpr int lastControl = firstDetailLabel + 4;

std::wstring read(HWND control) {
    const int count = GetWindowTextLengthW(control);
    std::wstring value(static_cast<std::size_t>(count) + 1, L'\0');
    GetWindowTextW(control, value.data(), count + 1);
    value.resize(static_cast<std::size_t>(count));
    return value;
}
std::optional<std::uint16_t> portNumber(const std::wstring& value) {
    if (value.empty() || value.size() > 5 || value.find_first_not_of(L"0123456789") != std::wstring::npos)
        return {};
    const auto number = std::wcstoul(value.c_str(), nullptr, 10);
    if (!number || number > 65535) return {};
    return static_cast<std::uint16_t>(number);
}
std::vector<RECT> monitorWorkAreas() {
    std::vector<RECT> areas;
    const BOOL complete = EnumDisplayMonitors(nullptr, nullptr, [](HMONITOR monitor, HDC, LPRECT, LPARAM context) -> BOOL {
        MONITORINFO info{};
        info.cbSize = sizeof(info);
        if (GetMonitorInfoW(monitor, &info) && !IsRectEmpty(&info.rcWork))
            reinterpret_cast<std::vector<RECT>*>(context)->push_back(info.rcWork);
        return TRUE;
    }, reinterpret_cast<LPARAM>(&areas));
    if (!complete) return {};
    std::ranges::sort(areas, [](const RECT& a, const RECT& b) {
        return std::tie(a.left, a.top, a.right, a.bottom) < std::tie(b.left, b.top, b.right, b.bottom);
    });
    return areas;
}
class Window {
public:
    Window(bool elevated, NetworkService* service, AboutActions& update, Session::OpenDevice openDevice)
        : elevated_(elevated), service_(service), update_(update), openDevice_(std::move(openDevice)) {
        if (service_) {
            const auto issue = service_->startupIssue();
            if (!issue.empty()) { statusText_ = issue; statusError_ = true; }
        }
    }
    ~Window() {
        DeleteObject(font_);
        DeleteObject(sectionFont_);
        DeleteObject(dirtyBrush_);
        DeleteObject(infoBrush_);
        if (resizeTheme_) CloseThemeData(resizeTheme_);
    }
    void centerAtStartup(const RECT& work) {
        RECT bounds{0, 0, scale(minimum_.cx), scale(minimum_.cy) + statusBarHeight()};
        AdjustWindowRectExForDpi(&bounds, WS_OVERLAPPEDWINDOW, TRUE, 0, dpi_);
        bounds = centerWindowInWorkArea(bounds, work);
        SetWindowPos(hwnd_, nullptr, bounds.left, bounds.top, bounds.right - bounds.left,
                     bounds.bottom - bounds.top, SWP_NOZORDER | SWP_NOACTIVATE);
        workAreas_ = monitorWorkAreas();
    }
    static LRESULT CALLBACK procedure(HWND hwnd, UINT message, WPARAM wparam, LPARAM lparam) {
        auto self = reinterpret_cast<Window*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
        if (message == WM_NCCREATE) {
            self = static_cast<Window*>(reinterpret_cast<CREATESTRUCTW*>(lparam)->lpCreateParams);
            self->hwnd_ = hwnd;
            SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
        }
        if (!self) return DefWindowProcW(hwnd, message, wparam, lparam);
        return self->dispatch(message, wparam, lparam);
    }
private:
    void queueDisplayCheck() {
        if (!displayCheckPending_) displayCheckPending_ = PostMessageW(hwnd_, checkDisplayAreas, 0, 0) != FALSE;
    }
    RECT draggableCaption() const {
        TITLEBARINFOEX info{};
        info.cbSize = sizeof(info);
        SendMessageW(hwnd_, WM_GETTITLEBARINFOEX, 0, reinterpret_cast<LPARAM>(&info));
        // The standard caption rectangle excludes the system menu and includes the buttons.
        auto caption = info.rcTitleBar;
        for (int i = 2; i <= CCHILDREN_TITLEBAR; ++i) {
            RECT overlap{};
            if (!(info.rgstate[i] & STATE_SYSTEM_INVISIBLE) && IntersectRect(&overlap, &caption, &info.rgrect[i]))
                caption.right = overlap.left;
        }
        return caption;
    }
    void checkWorkAreas() {
        if (sizeLoop_) return;
        displayCheckPending_ = false;
        auto areas = monitorWorkAreas();
        if (areas.empty() || std::ranges::equal(workAreas_, areas, [](const RECT& a, const RECT& b) {
            return EqualRect(&a, &b) != FALSE;
        })) return;

        if (IsWindowVisible(hwnd_) && !IsIconic(hwnd_) && !IsZoomed(hwnd_)) {
            RECT bounds{};
            MONITORINFO info{};
            info.cbSize = sizeof(info);
            if (GetWindowRect(hwnd_, &bounds) &&
                GetMonitorInfoW(MonitorFromRect(&bounds, MONITOR_DEFAULTTONEAREST), &info)) {
                if (const auto origin = windowRecoveryOrigin(bounds, draggableCaption(), workAreas_, areas, info.rcWork))
                    SetWindowPos(hwnd_, nullptr, origin->x, origin->y, 0, 0, SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
            }
        }
        workAreas_ = std::move(areas);
    }
    struct Item { HWND handle; std::wstring caption; };
    HWND control(int id) const { return handles_[id]; }
    void set(int id, const std::wstring& value) {
        if (read(control(id)) != value) SetWindowTextW(control(id), value.c_str());
    }
    void showError(const wchar_t* message) {
        statusError_ = true;
        statusText_ = message;
        renderStatus();
    }
    bool highContrast() const { return highContrast_; }
    void refreshContrast() {
        HIGHCONTRASTW hc{};
        hc.cbSize = sizeof(hc);
        highContrast_ = SystemParametersInfoW(SPI_GETHIGHCONTRAST, sizeof(hc), &hc, 0) &&
                        (hc.dwFlags & HCF_HIGHCONTRASTON) != 0;
    }

    void add(int id, const wchar_t* kind, const wchar_t* text, DWORD styles, DWORD extended = 0) {
        HWND item = CreateWindowExW(extended, kind, text, WS_CHILD | WS_VISIBLE | WS_CLIPSIBLINGS | styles,
                                    0, 0, 0, 0, hwnd_, reinterpret_cast<HMENU>(static_cast<INT_PTR>(id)),
                                    GetModuleHandleW(nullptr), nullptr);
        handles_[id] = item;
        SetWindowSubclass(item, childProcedure, 1, reinterpret_cast<DWORD_PTR>(this));
        items_.push_back({item, std::wstring_view(kind) == L"EDIT" ? L"" : text});
    }
    static LRESULT CALLBACK childProcedure(HWND child, UINT message, WPARAM w, LPARAM l, UINT_PTR, DWORD_PTR data) {
        auto self = reinterpret_cast<Window*>(data);
        if (message == WM_SETFOCUS)
            PostMessageW(self->hwnd_, revealFocus, reinterpret_cast<WPARAM>(child), 0);
        const int id = GetDlgCtrlID(child);
        if (self->sizing_ && (message == WM_PRINT || message == WM_PRINTCLIENT) && self->previewBounds(id))
            return 0;
        if (self->sizing_ && (message == WM_ENABLE || message == CB_SETCURSEL || message == CB_RESETCONTENT ||
                             message == WM_SETFOCUS || message == WM_KILLFOCUS)) {
            if (const auto* preview = self->previewBounds(id))
                InvalidateRect(self->hwnd_, preview, FALSE);
        }
        if (id == results && ((message == WM_SIZE && std::max(0, LOWORD(l) - 1) != self->columnWidth_) ||
            (message == WM_STYLECHANGED && static_cast<int>(w) == GWL_STYLE &&
             ((reinterpret_cast<STYLESTRUCT*>(l)->styleOld ^ reinterpret_cast<STYLESTRUCT*>(l)->styleNew) & WS_VSCROLL))))
            self->requestColumnFit();
        if (id >= firstDetail && id < firstDetail + 5 && message == WM_KEYDOWN &&
            w == 'A' && (GetKeyState(VK_CONTROL) & 0x8000)) {
            SendMessageW(child, EM_SETSEL, 0, -1);
            return 0;
        }
        if (message == WM_NCDESTROY) RemoveWindowSubclass(child, childProcedure, 1);
        return DefSubclassProc(child, message, w, l);
    }
    void reveal(HWND child) {
        if (!IsChild(hwnd_, child) || !IsWindowVisible(child)) return;
        RECT item{};
        GetWindowRect(child, &item);
        MapWindowPoints(nullptr, hwnd_, reinterpret_cast<POINT*>(&item), 2);
        const auto client = contentViewport();
        auto offset = [](int start, int end, int extent) {
            if (start < 0) return start;
            return end > extent ? end - extent : 0;
        };
        scroll_.x += offset(item.left, item.right, client.right);
        scroll_.y += offset(item.top, item.bottom, client.bottom);
        arrange();
    }
    void scrollBar(int bar, int request) {
        SCROLLINFO info{};
        info.cbSize = sizeof(info);
        info.fMask = SIF_ALL;
        GetScrollInfo(hwnd_, bar, &info);
        int next = info.nPos;
        switch (request) {
        case SB_LINEUP: next -= scale(24); break;
        case SB_LINEDOWN: next += scale(24); break;
        case SB_PAGEUP: next -= info.nPage; break;
        case SB_PAGEDOWN: next += info.nPage; break;
        case SB_TOP: next = info.nMin; break;
        case SB_BOTTOM: next = info.nMax; break;
        case SB_THUMBTRACK:
        case SB_THUMBPOSITION: next = info.nTrackPos; break;
        default: return;
        }
        (bar == SB_HORZ ? scroll_.x : scroll_.y) = next;
        arrange();
    }
    void label(int id, const wchar_t* text = L"", DWORD extra = 0) { add(id, L"STATIC", text, SS_NOPREFIX | extra); }
    void edit(int id, const wchar_t* text = L"", bool numeric = false) {
        add(id, L"EDIT", text, WS_TABSTOP | ES_AUTOHSCROLL | (numeric ? ES_NUMBER : 0), WS_EX_CLIENTEDGE);
        SendMessageW(control(id), EM_SETLIMITTEXT, numeric ? 5 : 64, 0);
    }
    void button(int id, const wchar_t* text) { add(id, L"BUTTON", text, WS_TABSTOP | BS_PUSHBUTTON); }
    void combo(int id) { add(id, L"COMBOBOX", L"", WS_TABSTOP | CBS_DROPDOWNLIST | WS_VSCROLL); }
    void option(int id, const wchar_t* text) {
        SendMessageW(control(id), CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(text));
    }
    void choose(int id, int index) { SendMessageW(control(id), CB_SETCURSEL, index, 0); }
    int selection(int id) const { return static_cast<int>(SendMessageW(control(id), CB_GETCURSEL, 0, 0)); }

    static constexpr wchar_t settingsKey[] = L"Software\\E1682Config";
    std::wstring preference(const wchar_t* name) const {
        wchar_t buf[128]{};
        DWORD size = sizeof(buf);
        return RegGetValueW(HKEY_CURRENT_USER, settingsKey, name, RRF_RT_REG_SZ, nullptr, buf, &size)
            == ERROR_SUCCESS ? buf : L"";
    }
    void savePreference(const wchar_t* name, const std::wstring& value) {
        RegSetKeyValueW(HKEY_CURRENT_USER, settingsKey, name, REG_SZ, value.c_str(),
                        static_cast<DWORD>((value.size() + 1) * sizeof(wchar_t)));
    }
    std::wstring tr(const std::wstring& pair) const {
        const auto sep = pair.find(L" / ");
        if (sep == std::wstring::npos) return pair;
        return english_ ? pair.substr(sep + 3) : pair.substr(0, sep);
    }
    void renderProgress() {
        const auto& p = progress_;
        int active = scanning_ ? progressBar : progressStill;
        if (active != visibleProgress_) {
            ShowWindow(control(scanning_ ? progressStill : progressBar), SW_HIDE);
            ShowWindow(control(active), SW_SHOWNOACTIVATE);
            visibleProgress_ = active;
        }
        const auto bar = control(active);
        if (SendMessageW(bar, PBM_GETRANGE, FALSE, 0) != (p.total ? p.total : 508))
            SendMessageW(bar, PBM_SETRANGE32, 0, p.total ? p.total : 508);
        if (SendMessageW(bar, PBM_GETPOS, 0, 0) != p.checked)
            SendMessageW(bar, PBM_SETPOS, p.checked, 0);
        auto label = p.stopped ? tr(L"已停止 / Stopped") : tr(L"已检查 / Checked");
        set(progressText, p.total ? label + L" " + std::to_wstring(p.checked) + L" / " +
            std::to_wstring(p.total) + L"     " + tr(L"发现 / Found") + L" " +
            std::to_wstring(p.found) : L"");
        std::wstring notes;
        for (const auto& skipped : p.skipped) {
            if (!notes.empty()) notes += L" · ";
            notes += formatIp(skipped.first.base) + L"/" + std::to_wstring(skipped.first.prefix) +
                     L" " + tr(skipped.second);
        }
        if (!p.nativeNote.empty()) {
            if (!notes.empty()) notes += L" · ";
            notes += tr(p.nativeNote);
        }
        setStatusPart(2, notes);
        const auto hint = tr(scanning_
            ? L"正在搜索局域网中的 E1682 设备… / Searching for E1682 devices…"
            : (p.total > 0
                ? L"未发现设备，请检查网卡、网段或端口设置 / No devices found. Check the adapter, subnet, or port."
                : L"点击“搜索”发现设备，双击结果即可连接 / Click Search to discover devices, then double-click a result to connect"));
        if (emptyHint_ != hint) {
            emptyHint_ = hint;
            if (hits_.empty()) InvalidateRect(control(results), nullptr, TRUE);
        }
    }
    int statusBarHeight() const {
        return footerHeight_;
    }
    RECT contentViewport() const {
        RECT client{};
        GetClientRect(hwnd_, &client);
        client.bottom = std::max<LONG>(0, client.bottom - statusBarHeight());
        return client;
    }
    void setStatusPart(unsigned part, const std::wstring& text) {
        if (statusParts_[part] == text) return;
        statusParts_[part] = text;
        const auto value = reinterpret_cast<LPARAM>(statusParts_[part].c_str());
        // Native pane zero is the leading margin.
        SendDlgItemMessageW(hwnd_, statusBar, SB_SETTEXTW, part + 1, value);
        SendDlgItemMessageW(hwnd_, statusBar, SB_SETTIPTEXTW, part + 1, value);
    }
    void renderStatus() {
        auto text = tr(statusText_);
        if (phase_ == Phase::offline && pending_ && previous_)
            text += L"   " + tr(L"旧地址 / Previous") + L" " + formatEndpoint(previous_->endpoint) +
                    L" → " + formatEndpoint(pending_->endpoint);
        setStatusPart(0, text);
        setStatusPart(3, linkPath_ == LinkPath::directed ? tr(L"按 MAC 定向 / MAC-directed TCP") :
                         linkPath_ == LinkPath::tcp ? tr(L"普通 TCP / Standard TCP") : L"");
    }
    void setTooltip(int id, const std::wstring& text) {
        if (!tooltip_) return;
        TOOLINFOW info{};
        info.cbSize = sizeof(info);
        info.uFlags = TTF_IDISHWND | TTF_SUBCLASS;
        info.hwnd = hwnd_;
        info.uId = reinterpret_cast<UINT_PTR>(control(id));
        const bool exists = SendMessageW(tooltip_, TTM_GETTOOLINFOW, 0, reinterpret_cast<LPARAM>(&info)) != 0;
        info.lpszText = const_cast<wchar_t*>(text.c_str());
        SendMessageW(tooltip_, exists ? TTM_UPDATETIPTEXTW : TTM_ADDTOOLW, 0, reinterpret_cast<LPARAM>(&info));
    }
    void populateAdapters(const std::wstring& key, Ip source, bool startup = false) {
        options_ = adapters();
        SendMessageW(control(adapter), CB_RESETCONTENT, 0, 0);
        for (const auto& a : options_)
            option(adapter, (a.name + L" · " + formatIp(a.binding.source)).c_str());
        int selected = adapterIndex(options_, key, source);
        if (selected < 0 || (startup && !options_[selected].physical)) selected = 0;
        if (!options_.empty()) choose(adapter, selected);

        for (int i = static_cast<int>(hits_.size()); i-- > 0;) {
            auto& a = hits_[i].target.adapter;
            const int match = adapterIndex(options_, a.key, a.binding.source);
            if (match < 0) {
                hits_.erase(hits_.begin() + i);
                ListView_DeleteItem(control(results), i);
            } else {
                a = options_[match];
                ListView_SetItemText(control(results), i, 2, a.name.data());
            }
        }
        progress_.found = static_cast<unsigned>(hits_.size());
        renderProgress();
    }
    void language() {
        CheckMenuRadioItem(languageMenu_, chinese, english, english_ ? english : chinese, MF_BYCOMMAND);
        SetWindowTextW(hwnd_, tr(L"E1682 配置工具 / E1682 Configuration").c_str());
        HMENU bar = GetMenu(hwnd_);
        ModifyMenuW(bar, 0, MF_BYPOSITION | MF_POPUP, reinterpret_cast<UINT_PTR>(settingsMenu_), tr(L"设置 / Settings").c_str());
        ModifyMenuW(bar, 2, MF_BYPOSITION | MF_POPUP, reinterpret_cast<UINT_PTR>(helpMenu_), tr(L"帮助 / Help").c_str());
        ModifyMenuW(settingsMenu_, searchSettings, MF_BYCOMMAND, searchSettings, tr(L"搜索参数… / Search settings…").c_str());
        ModifyMenuW(settingsMenu_, refreshAdapters, MF_BYCOMMAND, refreshAdapters, tr(L"刷新网卡 / Refresh adapters").c_str());
        ModifyMenuW(helpMenu_, about, MF_BYCOMMAND, about, tr(L"关于… / About…").c_str());
        for (auto& item : items_)
            if (!item.caption.empty()) SetWindowTextW(item.handle, tr(item.caption).c_str());
        const wchar_t* headers[] = {L"设备地址 / Endpoint", L"MAC", L"网卡 / Adapter", L"设备 ID / Device ID"};
        for (int i = 0; i < 4; ++i) {
            auto text = tr(headers[i]);
            LVCOLUMNW c{};
            c.mask = LVCF_TEXT;
            c.pszText = text.data();
            ListView_SetColumn(control(results), i, &c);
        }
        const int selected = std::max(0, selection(scope));
        SendMessageW(control(scope), CB_RESETCONTENT, 0, 0);
        option(scope, (tr(L"推荐 / Recommended") + L" · 192.168.0.* + 192.168.1.*").c_str());
        option(scope, tr(L"当前网段 / Current subnet").c_str());
        option(scope, tr(L"自定义 / Custom subnet").c_str());
        choose(scope, selected);
        SendMessageW(control(scope), CB_SETDROPPEDWIDTH, scale(300), 0);
        auto cue = [&](int id, const wchar_t* value) {
            SendMessageW(control(id), EM_SETCUEBANNER, FALSE, reinterpret_cast<LPARAM>(value));
        };
        cue(subnet, L"192.168.1.0/24");
        cue(searchPort, L"6000");
        cue(host, L"192.168.1.250");
        cue(port, L"6000");
        cue(newIp, L"192.168.1.250");
        cue(newPort, L"6000");
        cue(gateway, L"192.168.1.1");
        cue(mask, L"255.255.255.0");
        cue(mac, L"AA-BB-CC-DD-EE-FF");
        cue(rate, L"1.984–200 kS/s");
        setTooltip(scope, tr(L"推荐范围会同时扫描 192.168.0.* 与 192.168.1.*，并优先当前网卡所在网段 / Recommended scans both 192.168.0.* and 192.168.1.*, starting with the adapter's subnet"));
        setTooltip(subnet, tr(L"输入 CIDR 网段（/24 至 /30），例如 192.168.1.0/24 / Enter an IPv4 CIDR subnet from /24 to /30, e.g. 192.168.1.0/24"));
        setTooltip(networkApply, tr(L"第 1 次点击发送网络参数，按钮变为“重启生效”后再点击以重启并核验新地址 / First click sends network settings; click again when it becomes Restart to apply"));
        setTooltip(restart, tr(L"直接重启当前已连接的 E1682 设备 / Soft-restart the currently connected E1682 device"));
        setTooltip(restore, tr(L"选择需要恢复为出厂默认值的参数项目 / Choose individual settings to restore to factory defaults"));
        setTooltip(mac, tr(L"修改后随网络参数一起生效；未修改时保持设备当前 MAC / Applied with network settings when edited; otherwise keeps current MAC"));
        setTooltip(rate, tr(L"采样率约 1.983673–200 kS/s。目标值按整数分频取整，应用后显示实际读回值并保存为上电配置。 / About 1.983673–200 kS/s. The target is rounded to an integer divider. Apply saves the setting and displays the actual readback."));
        if (hits_.empty()) InvalidateRect(control(results), nullptr, TRUE);
        renderStatus();
        renderProgress();
        renderDeviceDetails();
        enable();
        DrawMenuBar(hwnd_);
        arrange();
    }
    void create() {
        const auto workers = portNumber(preference(L"ScanWorkers"));
        const auto interval = portNumber(preference(L"ScanIntervalMs"));
        if (workers && interval && ScanSettings{*workers, *interval}.valid()) scanSettings_ = {*workers, *interval};
        dirtyBrush_ = CreateSolidBrush(RGB(255, 250, 232));
        infoBrush_ = CreateSolidBrush(RGB(246, 248, 250));
        tooltip_ = CreateWindowExW(WS_EX_TOPMOST, TOOLTIPS_CLASSW, nullptr,
                                   WS_POPUP | TTS_ALWAYSTIP | TTS_NOPREFIX,
                                   CW_USEDEFAULT, CW_USEDEFAULT, CW_USEDEFAULT, CW_USEDEFAULT,
                                   hwnd_, nullptr, GetModuleHandleW(nullptr), nullptr);
        HMENU bar = CreateMenu();
        settingsMenu_ = CreatePopupMenu();
        languageMenu_ = CreatePopupMenu();
        helpMenu_ = CreatePopupMenu();
        AppendMenuW(settingsMenu_, MF_STRING, searchSettings, L"搜索参数…");
        AppendMenuW(settingsMenu_, MF_STRING, refreshAdapters, L"刷新网卡");
        AppendMenuW(languageMenu_, MF_STRING, chinese, L"简体中文");
        AppendMenuW(languageMenu_, MF_STRING, english, L"English");
        AppendMenuW(helpMenu_, MF_STRING, about, L"关于…");
        AppendMenuW(bar, MF_POPUP, reinterpret_cast<UINT_PTR>(settingsMenu_), L"设置");
        AppendMenuW(bar, MF_POPUP, reinterpret_cast<UINT_PTR>(languageMenu_), L"语言 / Language");
        AppendMenuW(bar, MF_POPUP, reinterpret_cast<UINT_PTR>(helpMenu_), L"帮助");
        SetMenu(hwnd_, bar);
        refreshContrast();
        menuColors();

        label(searchTitle, L"设备搜索 / Device discovery");
        label(adapterLabel, L"选择网卡 / Network adapter");
        combo(adapter);
        label(scopeLabel, L"搜索范围 / Search range");
        combo(scope);
        label(cidrLabel, L"自定义网段 / IPv4 subnet");
        edit(subnet, L"192.168.1.0/24");
        label(searchPortLabel, L"搜索端口 / Search port");
        edit(searchPort, L"6000", true);
        button(search, L"搜索 / Search");
        add(progressBar, PROGRESS_CLASSW, L"", PBS_SMOOTH);
        add(progressStill, PROGRESS_CLASSW, L"", PBS_SMOOTH);
        SetWindowTheme(control(progressStill), L"", L"");
        SendMessageW(control(progressStill), PBM_SETBARCOLOR, 0, GetSysColor(COLOR_GRAYTEXT));
        label(progressText, L"", SS_RIGHT);
        add(results, WC_LISTVIEWW, L"", WS_TABSTOP | LVS_REPORT | LVS_SINGLESEL | LVS_SHOWSELALWAYS | LVS_NOSORTHEADER, WS_EX_CLIENTEDGE);
        SetWindowTheme(control(results), L"Explorer", nullptr);
        ListView_SetExtendedListViewStyle(control(results), LVS_EX_FULLROWSELECT | LVS_EX_DOUBLEBUFFER);
        for (int i = 0; i < 4; ++i) {
            LVCOLUMNW c{};
            c.mask = LVCF_TEXT;
            c.pszText = const_cast<wchar_t*>(L"");
            ListView_InsertColumn(control(results), i, &c);
        }
        label(configTitle, L"设备连接与配置 / Connection and settings");
        label(hostLabel, L"设备 IP / Device IP");
        edit(host, L"192.168.1.250");
        label(portLabel, L"端口 / Port");
        edit(port, L"6000", true);
        button(connect, L"连接 / Connect");
        button(restart, L"软重启 / Soft restart");
        button(restore, L"恢复默认设置… / Restore defaults…");
        const wchar_t* details[]{L"设备 ID / Device ID", L"硬件版本 / Hardware", L"固件版本 / Firmware",
                                 L"启动次数 / Boot count", L"DIV"};
        for (int i = 0; i < 5; ++i) {
            label(firstDetailLabel + i, details[i]);
            add(firstDetail + i, L"EDIT", L"—", WS_TABSTOP | ES_READONLY | ES_AUTOHSCROLL, WS_EX_CLIENTEDGE);
        }
        const wchar_t* names[]{L"IP 地址 / IP address", L"端口 / Port", L"网关 / Gateway",
                              L"子网掩码 / Subnet mask", L"MAC 地址 / MAC address"};
        for (int i = 0; i < 5; ++i) {
            label(firstNetworkLabel + i, names[i]);
            edit(newIp + i, L"", (newIp + i) == newPort);
        }
        button(networkApply, L"应用网络 / Apply network");
        label(rangeLabel, L"输入量程 / Input range");
        combo(range);
        option(range, L"±5 V");
        option(range, L"±10 V");
        button(rangeApply, L"应用 / Apply");
        label(rateLabel, L"采样率（kS/s） / Sample rate (kS/s)");
        edit(rate);
        button(rateApply, L"应用 / Apply");
        handles_[statusBar] = CreateWindowExW(0, STATUSCLASSNAMEW, L"", WS_CHILD | WS_VISIBLE | WS_CLIPSIBLINGS | SBT_TOOLTIPS,
            0, 0, 0, 0, hwnd_, reinterpret_cast<HMENU>(static_cast<INT_PTR>(statusBar)),
            GetModuleHandleW(nullptr), nullptr);
        // Scrollable controls can extend into the footer in a small viewport.
        SetWindowPos(control(statusBar), HWND_TOP, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
        populateAdapters(preference(L"Adapter"), parseIp(preference(L"AdapterSource")).value_or(0), true);
        fontAndLayout(GetDpiForWindow(hwnd_));
        language();
        session_ = std::make_unique<Session>(elevated_, [this] { PostMessageW(hwnd_, changed, 0, 0); },
                                             service_, std::move(openDevice_));
        enable();
    }
    void fontAndLayout(UINT dpi, const RECT* suggested = nullptr) {
        dpi_ = dpi ? dpi : 96;
        auto style = messageFont(dpi_);
        auto oldFont = font_, oldSection = sectionFont_;
        font_ = CreateFontIndirectW(&style);
        style.lfWeight = FW_SEMIBOLD;
        style.lfHeight = MulDiv(style.lfHeight, 110, 100);
        sectionFont_ = CreateFontIndirectW(&style);
        for (auto& item : items_) {
            const auto id = GetDlgCtrlID(item.handle);
            auto font = font_;
            if (id == searchTitle || id == configTitle) font = sectionFont_;
            SendMessageW(item.handle, WM_SETFONT, reinterpret_cast<WPARAM>(font), FALSE);
        }
        DeleteObject(oldFont);
        SendDlgItemMessageW(hwnd_, statusBar, WM_SETFONT, reinterpret_cast<WPARAM>(font_), FALSE);
        DeleteObject(oldSection);
        if (tooltip_) {
            SendMessageW(tooltip_, WM_SETFONT, reinterpret_cast<WPARAM>(font_), FALSE);
            SendMessageW(tooltip_, TTM_SETMAXTIPWIDTH, 0, scale(300));
        }
        setWindowIcons(hwnd_, dpi_);
        if (sizing_) refreshResizeTheme();
        measureLayout();
        if (suggested) {
            applyingDpiBounds_ = true;
            SetWindowPos(hwnd_, nullptr, suggested->left, suggested->top, suggested->right - suggested->left,
                         suggested->bottom - suggested->top, SWP_NOZORDER | SWP_NOACTIVATE);
            applyingDpiBounds_ = false;
        }
        arrange();
        RedrawWindow(hwnd_, nullptr, nullptr, RDW_INVALIDATE | RDW_ERASE | RDW_ALLCHILDREN);
    }
    int scale(int value) const { return MulDiv(value, dpi_, 96); }
    int logical(int pixels) const { return MulDiv(pixels, 96, dpi_); }
    int logicalCeiling(int pixels) const {
        const int dpi = static_cast<int>(dpi_);
        return (pixels * 96 + dpi - 1) / dpi;
    }
    void measureLayout() {
        const HWND footer = control(statusBar);
        SendMessageW(footer, WM_SIZE, 0, 0);
        RECT measured{};
        GetWindowRect(footer, &measured);
        footerHeight_ = measured.bottom - measured.top;
        RECT client{};
        GetClientRect(hwnd_, &client);
        footerClient_ = {client.right, client.bottom};
        footerParts_.fill(0);
        int footerBorders[3]{};
        SendMessageW(footer, SB_GETBORDERS, 0, reinterpret_cast<LPARAM>(footerBorders));
        metrics_.footerInset = std::max(1, scale(edge) - footerBorders[2] - scale(2));

        HDC dc = GetDC(hwnd_);
        const auto previous = SelectObject(dc, font_);
        auto textWidth = [&](std::wstring_view caption) {
            SIZE extent{};
            GetTextExtentPoint32W(dc, caption.data(), static_cast<int>(caption.size()), &extent);
            return static_cast<int>(extent.cx);
        };
        TEXTMETRICW tm{};
        GetTextMetricsW(dc, &tm);
        metrics_.line = logicalCeiling(tm.tmHeight);
        metrics_.field = controlHeight(metrics_.line);
        metrics_.actionWidth = metrics_.readWidth = 0;
        for (const auto* caption : {L"连接", L"断开", L"正在连接…", L"软重启", L"恢复默认设置…",
                                    L"Connect", L"Disconnect", L"Connecting…", L"Soft restart", L"Restore defaults…"})
            metrics_.actionWidth = std::max(metrics_.actionWidth, logicalCeiling(textWidth(caption)) + 20);
        for (const auto* caption : {L"最后回读  00:00:00", L"Last read  00:00:00"})
            metrics_.readWidth = std::max(metrics_.readWidth, textWidth(caption) + scale(18));
        metrics_.labelWidth = 110;
        for (const auto* caption : {L"IP 地址", L"端口", L"网关", L"子网掩码", L"MAC 地址", L"输入量程",
                                    L"采样率（kS/s）", L"IP address", L"Port", L"Gateway", L"Subnet mask",
                                    L"MAC address", L"Input range", L"Sample rate (kS/s)"})
            metrics_.labelWidth = std::max(metrics_.labelWidth, logicalCeiling(textWidth(caption)) + gap);

        SelectObject(dc, sectionFont_);
        GetTextMetricsW(dc, &tm);
        metrics_.titleHeight = logicalCeiling(tm.tmHeight) + 3;
        for (const auto& item : items_) {
            const int id = GetDlgCtrlID(item.handle);
            if (id != searchTitle && id != configTitle) continue;
            const std::wstring_view caption(item.caption);
            const auto separator = caption.find(L" / ");
            auto& widths = metrics_.titles[id == configTitle];
            widths[0] = logicalCeiling(textWidth(caption.substr(0, separator))) + 8;
            widths[1] = logicalCeiling(textWidth(caption.substr(separator + 3))) + 8;
        }
        SelectObject(dc, previous);
        ReleaseDC(hwnd_, dc);

        const auto list = control(results);
        GetWindowRect(ListView_GetHeader(list), &measured);
        const int rowHeight = HIWORD(ListView_ApproximateViewRect(list, -1, -1, 5)) -
                              HIWORD(ListView_ApproximateViewRect(list, -1, -1, 4));
        metrics_.listMinimum = logicalCeiling(measured.bottom - measured.top +
            5 * (rowHeight > 0 ? rowHeight : scale(metrics_.line + 6)) + 2 * GetSystemMetricsForDpi(SM_CYEDGE, dpi_));
        metrics_.verticalBar = GetSystemMetricsForDpi(SM_CXVSCROLL, dpi_);
        metrics_.horizontalBar = GetSystemMetricsForDpi(SM_CYHSCROLL, dpi_);

        // Win32 retains the requested drop height separately from the visible closed rectangle.
        const auto closedHeight = [&](int id, int dropHeight) {
            const HWND combo = control(id);
            RECT r{};
            GetWindowRect(combo, &r);
            SetWindowPos(combo, nullptr, 0, 0, std::max<LONG>(1, r.right - r.left), scale(dropHeight),
                         SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE);
            GetWindowRect(combo, &r);
            return static_cast<int>(r.bottom - r.top);
        };
        metrics_.adapterHeight = closedHeight(adapter, 220);
        metrics_.filterHeight = closedHeight(scope, 180);
        metrics_.rangeHeight = closedHeight(range, 140);
        for (auto& entry : placements_) entry.reset();
    }
    struct ComboPreview {
        int id;
        std::optional<RECT> bounds;
    };
    RECT* previewBounds(int id) {
        for (auto& combo : resizeCombos_)
            if (combo.id == id && combo.bounds) return &*combo.bounds;
        return nullptr;
    }
    int closedComboHeight(int id) const {
        if (id == adapter) return metrics_.adapterHeight;
        return id == range ? metrics_.rangeHeight : metrics_.filterHeight;
    }
    void refreshResizeTheme() {
        if (resizeTheme_) CloseThemeData(resizeTheme_);
        resizeTheme_ = sizing_ && !highContrast() ? OpenThemeData(hwnd_, L"COMBOBOX") : nullptr;
    }
    void beginResize() {
        sizing_ = true;
        refreshResizeTheme();
        // Moving a closed combo also resizes its list window. Mask it until the sizing loop ends.
        for (auto& preview : resizeCombos_) {
            const HWND combo = control(preview.id);
            if (!placements_[preview.id] || SendMessageW(combo, CB_GETDROPPEDSTATE, 0, 0)) continue;
            const auto emptyRegion = CreateRectRgn(0, 0, 0, 0);
            if (!emptyRegion) continue;
            if (!SetWindowRgn(combo, emptyRegion, FALSE)) {
                DeleteObject(emptyRegion);
                continue;
            }
            preview.bounds = placements_[preview.id];
            preview.bounds->bottom = preview.bounds->top + closedComboHeight(preview.id);
            InvalidateRect(hwnd_, &*preview.bounds, TRUE);
        }
    }
    void endResize() {
        if (!sizing_) return;
        sizing_ = false;
        refreshResizeTheme();
        for (auto& preview : resizeCombos_) {
            if (!preview.bounds) continue;
            InvalidateRect(hwnd_, &*preview.bounds, TRUE);
        }
        arrange();
        for (auto& preview : resizeCombos_) {
            if (!preview.bounds) continue;
            preview.bounds.reset();
            SetWindowRgn(control(preview.id), nullptr, TRUE);
        }
        if (scrollbar_[SB_HORZ][0] || scrollbar_[SB_VERT][0])
            RedrawWindow(hwnd_, nullptr, nullptr, RDW_INVALIDATE | RDW_FRAME | RDW_NOCHILDREN);
    }
    void paintResizeCombos(HDC dc) const {
        if (!sizing_) return;
        for (const auto& preview : resizeCombos_) {
            if (!preview.bounds || !RectVisible(dc, &*preview.bounds)) continue;
            const RECT box = *preview.bounds;
            const HWND combo = control(preview.id);
            const bool enabled = IsWindowEnabled(combo);
            RECT arrow = box;
            arrow.left = std::max(arrow.left, arrow.right - metrics_.verticalBar);
            if (resizeTheme_ &&
                SUCCEEDED(DrawThemeBackground(resizeTheme_, dc, CP_READONLY, enabled ? CBRO_NORMAL : CBRO_DISABLED, &box, nullptr))) {
                DrawThemeBackground(resizeTheme_, dc, CP_DROPDOWNBUTTONRIGHT, enabled ? CBXSR_NORMAL : CBXSR_DISABLED, &arrow, nullptr);
            } else {
                FillRect(dc, &box, GetSysColorBrush(enabled ? COLOR_WINDOW : COLOR_BTNFACE));
                FrameRect(dc, &box, GetSysColorBrush(COLOR_3DSHADOW));
                InflateRect(&arrow, -1, -1);
                DrawFrameControl(dc, &arrow, DFC_SCROLL, DFCS_SCROLLCOMBOBOX | (enabled ? 0 : DFCS_INACTIVE));
            }
            RECT text{box.left + scale(4), box.top + 1, arrow.left - scale(3), box.bottom - 1};
            const auto value = read(combo);
            const auto oldFont = SelectObject(dc, font_);
            const int oldMode = SetBkMode(dc, TRANSPARENT);
            const auto color = SetTextColor(dc, GetSysColor(enabled ? COLOR_WINDOWTEXT : COLOR_GRAYTEXT));
            DrawTextW(dc, value.c_str(), static_cast<int>(value.size()), &text,
                      DT_SINGLELINE | DT_VCENTER | DT_NOPREFIX | DT_END_ELLIPSIS);
            if (enabled && GetFocus() == combo) DrawFocusRect(dc, &text);
            SetTextColor(dc, color);
            SetBkMode(dc, oldMode);
            SelectObject(dc, oldFont);
        }
    }
    void arrange() {
        if (arranging_ || !font_ || !control(rateApply) || IsIconic(hwnd_)) return;
        RECT client{};
        GetClientRect(hwnd_, &client);
        if (!client.right || !client.bottom) return;
        arranging_ = true;
        const int x = edge + inset;
        const int line = metrics_.line, titleHeight = metrics_.titleHeight, field = metrics_.field;
        const int readWidth = metrics_.readWidth;
        const int rowPitch = field + 7;
        const int connectionY = line + 5;
        const int buttonsY = connectionY + field + gap;
        const int networkApplyY = 5 * rowPitch;
        const int detailsY = std::max(buttonsY + field + gap, networkApplyY + field + gap - 3 * rowPitch);
        const int bodyHeight = detailsY + 4 * rowPitch + field;
        const int filtersY = titleTop + titleHeight + 7;
        const int controlsY = filtersY + line + 5;
        const int searchY = controlsY + field + 8, listY = searchY + field + 8;
        minimum_ = {std::max(baseWidth, 2 * (x + inset + 3 * metrics_.actionWidth + 2 * gap)),
            std::max(baseHeight, listY + metrics_.listMinimum + 10 +
            sectionGap + titleHeight + 8 + bodyHeight + edge + inset)};

        const DWORD oldStyle = GetWindowLongW(hwnd_, GWL_STYLE);
        const bool oldHorizontal = (oldStyle & WS_HSCROLL) != 0, oldVertical = (oldStyle & WS_VSCROLL) != 0;
        const int availableWidth = client.right + (oldVertical ? metrics_.verticalBar : 0);
        const int availableHeight = client.bottom - statusBarHeight() + (oldHorizontal ? metrics_.horizontalBar : 0);
        bool horizontal = false, vertical = false;
        for (int pass = 0; pass < 3; ++pass) {
            horizontal = availableWidth - (vertical ? metrics_.verticalBar : 0) < scale(minimum_.cx);
            vertical = availableHeight - (horizontal ? metrics_.horizontalBar : 0) < scale(minimum_.cy);
        }
        if (horizontal != oldHorizontal || vertical != oldVertical) {
            // Submit both axes as one frame change. The nested WM_SIZE is covered by this layout.
            const LONG bars = (horizontal ? WS_HSCROLL : 0) | (vertical ? WS_VSCROLL : 0);
            SetWindowLongW(hwnd_, GWL_STYLE, (oldStyle & ~(WS_HSCROLL | WS_VSCROLL)) | bars);
            SetWindowPos(hwnd_, nullptr, 0, 0, 0, 0,
                         SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE | SWP_FRAMECHANGED | SWP_DEFERERASE);
        }
        GetClientRect(hwnd_, &client);
        if (footerClient_.cx != client.right || footerClient_.cy != client.bottom) {
            SendDlgItemMessageW(hwnd_, statusBar, WM_SIZE, 0, 0);
            footerClient_ = {client.right, client.bottom};
        }
        client.bottom = std::max<LONG>(0, client.bottom - statusBarHeight());
        const int statusWidth = client.right;
        const int margin = metrics_.footerInset;
        const int readPart = std::min(readWidth, (statusWidth - margin) / 3);
        const int connectionPart = margin + (statusWidth - margin - readPart) * 2 / 5;
        const int pathWidth = std::min(scale(142), statusWidth / 4);
        const std::array parts{margin, connectionPart, connectionPart + readPart, statusWidth - pathWidth, -1};
        if (parts != footerParts_) {
            SendDlgItemMessageW(hwnd_, statusBar, SB_SETPARTS, parts.size(), reinterpret_cast<LPARAM>(parts.data()));
            if (footerParts_.back() != -1)
                SendDlgItemMessageW(hwnd_, statusBar, SB_SETTEXTW, SBT_NOBORDERS, reinterpret_cast<LPARAM>(L""));
            footerParts_ = parts;
        }
        const int width = std::max<int>(minimum_.cx, client.right * 96 / static_cast<int>(dpi_));
        const int height = std::max<int>(minimum_.cy, client.bottom * 96 / static_cast<int>(dpi_));
        const int right = width - x, mid = width / 2;
        const int col = mid - inset - x, rx = right - col;
        auto updateScroll = [&](int bar, bool visible, int content, int page, LONG& position) {
            position = std::clamp<LONG>(position, 0, std::max(0, content - page));
            auto& previous = scrollbar_[bar];
            if (!visible) {
                previous = {};
                position = 0;
                return;
            }
            const std::array<int,3> shape{content, page, position};
            if (shape == previous) return;
            SCROLLINFO info{sizeof(info), SIF_RANGE | SIF_PAGE | SIF_POS, 0, content - 1,
                            static_cast<UINT>(page), position, 0};
            // The size message already repaints the non-client frame during sizing.
            SetScrollInfo(hwnd_, bar, &info, !sizing_);
            previous = shape;
        };
        updateScroll(SB_HORZ, horizontal, scale(width), client.right, scroll_.x);
        updateScroll(SB_VERT, vertical, scale(height), client.bottom, scroll_.y);
        struct Move { int id; std::optional<RECT> old; };
        std::array<Move, lastControl + 1> moves{};
        unsigned moveCount = 0;
        const auto placePixels = [&](int id, int x, int y, int cw, int ch) {
            const RECT rect{x - scroll_.x, y - scroll_.y, x - scroll_.x + cw, y - scroll_.y + ch};
            auto& previous = placements_[id];
            if (sizing_) {
                if (auto* preview = previewBounds(id)) {
                    RECT closed = rect;
                    closed.bottom = closed.top + closedComboHeight(id);
                    if (!EqualRect(preview, &closed)) {
                        InvalidateRect(hwnd_, preview, TRUE);
                        InvalidateRect(hwnd_, &closed, TRUE);
                        *preview = closed;
                    }
                    return;
                }
            }
            if (previous && EqualRect(&*previous, &rect)) return;
            moves[moveCount++] = {id, previous};
            previous = rect;
        };
        auto place = [&](int id, int left, int top, int w, int h) {
            placePixels(id, scale(left), scale(top), scale(left + w) - scale(left), scale(top + h) - scale(top));
        };
        const auto heading = [&](int id, int y) {
            place(id, x, y, metrics_.titles[id == configTitle][english_], titleHeight);
        };

        const bool custom = selection(scope) == 2;
        const bool customChanged = custom != customVisible_;
        if (customChanged && !custom) {
            for (int id : {cidrLabel, subnet}) {
                ShowWindow(control(id), SW_HIDE);
                if (placements_[id]) InvalidateRect(hwnd_, &*placements_[id], TRUE);
            }
        }
        constexpr int portWidth = 84, subnetWidth = 148;
        const int portX = right - portWidth, cidrX = portX - gap - subnetWidth;
        const int filtersWidth = (custom ? cidrX : portX) - gap - x;
        const int adapterWidth = (filtersWidth - gap) * 44 / 100;
        const int scopeX = x + adapterWidth + gap;
        heading(searchTitle, titleTop);
        place(adapterLabel, x, filtersY, adapterWidth, line);
        place(adapter, x, controlsY, adapterWidth, 220);
        place(scopeLabel, scopeX, filtersY, filtersWidth - adapterWidth - gap, line);
        place(scope, scopeX, controlsY, filtersWidth - adapterWidth - gap, 180);
        if (custom) {
            place(cidrLabel, cidrX, filtersY, subnetWidth, line);
            placePixels(subnet, scale(cidrX), scale(controlsY), scale(cidrX + subnetWidth) - scale(cidrX), metrics_.filterHeight);
        }
        place(searchPortLabel, portX, filtersY, portWidth, line);
        placePixels(searchPort, scale(portX), scale(controlsY), scale(right) - scale(portX), metrics_.filterHeight);
        place(search, x, searchY, 108, field);
        const int barX = x + 108 + gap, countX = right - 224;
        for (int id : {progressBar, progressStill}) place(id, barX, searchY + (field - 14) / 2, countX - gap - barX, 14);
        place(progressText, countX, searchY + (field - line) / 2, right - countX, line);

        // Anchor the settings grid to the bottom; the list receives any extra window height.
        const int bodyY = height - edge - inset - bodyHeight;
        const int titleY = bodyY - titleHeight - 8;
        const int searchBottom = titleY - sectionGap;
        place(results, x, listY, right - x, std::max(24, searchBottom - 10 - listY));
        heading(configTitle, titleY);

        constexpr int devicePortWidth = 68;
        const int hostWidth = col - gap - devicePortWidth, leftPort = x + hostWidth + gap;
        place(hostLabel, x, bodyY, hostWidth, line);
        place(portLabel, leftPort, bodyY, devicePortWidth, line);
        place(host, x, bodyY + line + 5, hostWidth, field);
        place(port, leftPort, bodyY + line + 5, devicePortWidth, field);
        const int buttonSpan = scale(x + col) - scale(x) - 2 * scale(gap);
        const int buttonWidth = buttonSpan / 3, remainder = buttonSpan % 3;
        int buttonX = scale(x);
        const int buttonY = scale(bodyY + buttonsY);
        const int buttonHeight = scale(bodyY + buttonsY + field) - buttonY;
        placePixels(connect, buttonX, buttonY, buttonWidth, buttonHeight);
        buttonX += buttonWidth + scale(gap) + (remainder + 1) / 2;
        placePixels(restart, buttonX, buttonY, buttonWidth, buttonHeight);
        buttonX += buttonWidth + scale(gap) + remainder / 2;
        placePixels(restore, buttonX, buttonY, buttonWidth, buttonHeight);
        constexpr int detailLabelWidth = 110;
        for (int i = 0; i < 5; ++i) {
            const int y = bodyY + detailsY + i * rowPitch;
            place(firstDetailLabel + i, x, y + (field - line) / 2, detailLabelWidth - 4, line);
            if (i < 3) place(firstDetail + i, x + detailLabelWidth, y, col - detailLabelWidth, field);
            else placePixels(firstDetail + i, scale(x + detailLabelWidth), scale(y),
                             scale(x + col) - scale(x + detailLabelWidth), metrics_.rangeHeight);
        }

        const int labelWidth = metrics_.labelWidth;
        for (int i = 0; i < 5; ++i) {
            const int y = bodyY + i * rowPitch;
            place(firstNetworkLabel + i, rx, y + (field - line) / 2, labelWidth - 4, line);
            place(newIp + i, rx + labelWidth, y, col - labelWidth, field);
        }
        place(networkApply, rx + labelWidth, bodyY + networkApplyY, col - labelWidth, field);
        constexpr int applyWidth = 76;
        const int rangeY = bodyY + detailsY + 3 * rowPitch, rateY = rangeY + rowPitch;
        const int adcX = rx + labelWidth, applyX = right - applyWidth;
        const int adcWidth = applyX - gap - adcX;
        place(range, adcX, rangeY, adcWidth, 140);
        place(rangeLabel, rx, rangeY + (field - line) / 2, labelWidth, line);
        place(rateLabel, rx, rateY + (field - line) / 2, labelWidth, line);
        placePixels(rate, scale(adcX), scale(rateY), scale(adcX + adcWidth) - scale(adcX), metrics_.rangeHeight);
        placePixels(rangeApply, scale(applyX), scale(rangeY), scale(right) - scale(applyX), metrics_.rangeHeight);
        placePixels(rateApply, scale(applyX), scale(rateY), scale(right) - scale(applyX), metrics_.rangeHeight);

        const RECT newFrames[]{
            {scale(edge), scale(titleTop + titleHeight / 2), scale(width - edge), scale(searchBottom)},
            {scale(edge), scale(titleY + titleHeight / 2), scale(width - edge), scale(height - edge)}
        };
        const int newMiddle = scale(mid) - scroll_.x;
        const auto invalidateLine = [&](LONG left, LONG top, LONG right, LONG bottom) {
            const RECT strip{left, top, right, bottom};
            InvalidateRect(hwnd_, &strip, TRUE);
        };
        const auto invalidateOutline = [&](const RECT& rect) {
            if (IsRectEmpty(&rect)) return;
            const int edgeWidth = scale(6);
            invalidateLine(rect.left, rect.top, rect.right, rect.top + edgeWidth);
            invalidateLine(rect.left, rect.bottom - edgeWidth, rect.right, rect.bottom);
            invalidateLine(rect.left, rect.top, rect.left + edgeWidth, rect.bottom);
            invalidateLine(rect.right - edgeWidth, rect.top, rect.right, rect.bottom);
        };
        bool moveDivider = middleX_ != newMiddle;
        for (unsigned i = 0; i < std::size(frames_); ++i) {
            RECT translated = newFrames[i];
            OffsetRect(&translated, -scroll_.x, -scroll_.y);
            if (!EqualRect(&translated, &frames_[i])) {
                if (i == 1) {
                    if (!IsRectEmpty(&frames_[1]))
                        invalidateLine(middleX_, frames_[1].top, middleX_ + 1, frames_[1].bottom);
                    moveDivider = true;
                }
                invalidateOutline(frames_[i]);
                invalidateOutline(translated);
                frames_[i] = translated;
            } else if (i == 1 && middleX_ != newMiddle) {
                invalidateLine(middleX_, frames_[1].top, middleX_ + 1, frames_[1].bottom);
            }
        }
        if (moveDivider && !IsRectEmpty(&frames_[1]))
            invalidateLine(newMiddle, frames_[1].top, newMiddle + 1, frames_[1].bottom);
        middleX_ = newMiddle;

        if (moveCount) {
            auto batch = BeginDeferWindowPos(moveCount);
            // Native moves let controls size themselves. Queue painting after the whole batch.
            constexpr UINT flags = SWP_NOZORDER | SWP_NOACTIVATE | SWP_NOREDRAW;
            for (unsigned i = 0; batch && i < moveCount; ++i) {
                const int id = moves[i].id;
                const auto& r = *placements_[id];
                batch = DeferWindowPos(batch, control(id), nullptr, r.left, r.top, r.right - r.left, r.bottom - r.top, flags);
            }
            if (!batch || !EndDeferWindowPos(batch)) {
                for (unsigned i = 0; i < moveCount; ++i) {
                    const int id = moves[i].id;
                    const auto& r = *placements_[id];
                    SetWindowPos(control(id), nullptr, r.left, r.top, r.right - r.left, r.bottom - r.top, flags);
                }
            }
            for (unsigned i = 0; i < moveCount; ++i) {
                if (moves[i].old) InvalidateRect(hwnd_, &*moves[i].old, TRUE);
                RedrawWindow(control(moves[i].id), nullptr, nullptr, RDW_INVALIDATE | RDW_ERASE | RDW_FRAME);
            }
        }
        if (customChanged) {
            customVisible_ = custom;
            if (custom) {
                // The wider search range combo has finished moving out of the edit's area.
                for (int id : {cidrLabel, subnet}) {
                    ShowWindow(control(id), SW_SHOWNOACTIVATE);
                    RedrawWindow(control(id), nullptr, nullptr, RDW_INVALIDATE | RDW_ERASE | RDW_FRAME);
                }
            }
        }
        arranging_ = false;
        // Finish the current frame after the native size message unwinds. Share the
        // pending column message so geometry and painting use the same list width.
        if (sizing_) requestColumnFit();
    }
    void paintSections(HDC dc) const {
        if (highContrast()) {
            SetDCBrushColor(dc, GetSysColor(COLOR_3DSHADOW));
            auto brush = static_cast<HBRUSH>(GetStockObject(DC_BRUSH));
            for (int i = 0; i < 2; ++i) {
                RECT caption{};
                if (!GetWindowRect(control(i ? configTitle : searchTitle), &caption)) continue;
                MapWindowPoints(nullptr, hwnd_, reinterpret_cast<POINT*>(&caption), 2);
                const int saved = SaveDC(dc);
                ExcludeClipRect(dc, caption.left - scale(4), caption.top, caption.right, caption.bottom);
                FrameRect(dc, &frames_[i], brush);
                RestoreDC(dc, saved);
            }
            const auto& lower = frames_[1];
            RECT vertical{middleX_, lower.top + scale(9), middleX_ + 1, lower.bottom - scale(4)};
            FillRect(dc, &vertical, brush);
            return;
        }
        HPEN borderPen = CreatePen(PS_SOLID, 1, GetSysColor(COLOR_3DSHADOW));
        HPEN dividerPen = CreatePen(PS_SOLID, 1, RGB(218, 222, 228));
        HGDIOBJ oldPen = SelectObject(dc, borderPen);
        HGDIOBJ oldBrush = SelectObject(dc, GetStockObject(NULL_BRUSH));
        const int radius = scale(6);
        for (int i = 0; i < 2; ++i) {
            RECT caption{};
            if (!GetWindowRect(control(i ? configTitle : searchTitle), &caption)) continue;
            MapWindowPoints(nullptr, hwnd_, reinterpret_cast<POINT*>(&caption), 2);
            const int saved = SaveDC(dc);
            ExcludeClipRect(dc, caption.left - scale(5), caption.top, caption.right + scale(2), caption.bottom);
            RoundRect(dc, frames_[i].left, frames_[i].top, frames_[i].right, frames_[i].bottom, radius, radius);
            RestoreDC(dc, saved);
        }
        const auto& lower = frames_[1];
        SelectObject(dc, dividerPen);
        MoveToEx(dc, middleX_, lower.top + scale(10), nullptr);
        LineTo(dc, middleX_, lower.bottom - scale(10));
        SelectObject(dc, oldBrush);
        SelectObject(dc, oldPen);
        DeleteObject(borderPen);
        DeleteObject(dividerPen);
    }
    void requestColumnFit() {
        if (!columnFitPending_) columnFitPending_ = PostMessageW(hwnd_, fitColumns, 0, 0) != FALSE;
    }
    void resizeColumns() {
        columnFitPending_ = false;
        HWND list = control(results);
        if (!list) return;
        RECT rect{};
        GetClientRect(list, &rect);
        const int width = std::max(0L, rect.right - 1);
        if (width == columnWidth_) return;
        columnWidth_ = width;
        constexpr int edges[]{0, 24, 48, 77, 100};
        for (int i = 0; i < 4; ++i) {
            const int column = MulDiv(width, edges[i+1], 100) - MulDiv(width, edges[i], 100);
            if (ListView_GetColumnWidth(list, i) != column) ListView_SetColumnWidth(list, i, column);
        }
    }
    void menuColors() {
        MENUINFO info{};
        info.cbSize = sizeof(info);
        info.fMask = MIM_BACKGROUND;
        info.hbrBack = GetSysColorBrush(highContrast() ? COLOR_MENU : COLOR_BTNFACE);
        SetMenuInfo(GetMenu(hwnd_), &info);
    }
    void updateRestartCue(bool settingsChanged = false) {
        const bool pending = phase_ == Phase::restartPending;
        if (!settingsChanged && pending == cueVisible_) return;
        cueVisible_ = pending;
        cueBright_ = true;
        KillTimer(hwnd_, restartCueTimer);
        if (pending && !highContrast()) {
            BOOL animate = FALSE;
            if (SystemParametersInfoW(SPI_GETCLIENTAREAANIMATION, 0, &animate, 0) && animate)
                SetTimer(hwnd_, restartCueTimer, 800, nullptr);
        }
        if (HWND button = control(networkApply)) InvalidateRect(button, nullptr, FALSE);
    }
    LRESULT drawRestartCue(NMCUSTOMDRAW& draw) const {
        if (!cueVisible_) return CDRF_DODEFAULT;
        if (draw.dwDrawStage == CDDS_PREPAINT) return CDRF_NOTIFYPOSTPAINT;
        if (draw.dwDrawStage == CDDS_POSTPAINT) {
            auto brush = static_cast<HBRUSH>(GetStockObject(DC_BRUSH));
            COLORREF color = highContrast() ? GetSysColor(COLOR_BTNTEXT) :
                             cueBright_ ? RGB(176, 76, 0) : RGB(215, 134, 36);
            const auto old = SetDCBrushColor(draw.hdc, color);
            RECT edge = draw.rc;
            for (int i = 0; i < scale(2); ++i) {
                FrameRect(draw.hdc, &edge, brush);
                InflateRect(&edge, -1, -1);
            }
            SetDCBrushColor(draw.hdc, old);
        }
        return CDRF_DODEFAULT;
    }
    bool networkDirty() const {
        return dirty_.contains(newIp) || dirty_.contains(newPort) || dirty_.contains(mask) ||
               dirty_.contains(gateway) || dirty_.contains(mac);
    }
    void enable() {
        const bool offline = phase_ == Phase::offline;
        const bool ready = phase_ == Phase::ready && current_.has_value();
        for (int id : {adapter, scope, searchPort, subnet}) EnableWindow(control(id), !scanning_);
        EnableMenuItem(settingsMenu_, refreshAdapters, MF_BYCOMMAND | (scanning_ ? MF_GRAYED : MF_ENABLED));
        EnableWindow(control(search), !options_.empty() && !stopping_);
        set(search, tr(scanning_ ? L"停止搜索 / Stop search" : L"搜索 / Search"));
        for (int id : {host, port}) EnableWindow(control(id), offline);
        EnableWindow(control(connect), offline || ready || phase_ == Phase::restartPending);
        set(connect, tr(offline ? L"连接 / Connect" : phase_ == Phase::connecting
            ? L"正在连接… / Connecting…" : L"断开 / Disconnect"));
        for (int id : {newIp, newPort, gateway, mask, mac, restart, restore, range, rate, rangeApply, rateApply})
            EnableWindow(control(id), ready);
        const bool staged = phase_ == Phase::restartPending;
        EnableWindow(control(networkApply), staged || (ready && networkDirty()));
        updateRestartCue();
        set(networkApply, tr(staged ? L"重启生效 / Restart to apply" : L"应用网络 / Apply network"));
    }
    void renderDeviceDetails() {
        auto value = [&](const Id& id) { return current_ ? formatHex(id, L' ') : std::wstring(L"—"); };
        const Info empty{};
        const auto& info = current_ ? *current_ : empty;
        setStatusPart(1, tr(L"最后回读 / Last read") + L"  " + (current_ ? readTime_ : L"—"));
        const std::wstring values[]{value(info.id), value(info.hardware), value(info.firmware),
            current_ ? std::to_wstring(info.boot) : L"—", current_ ? std::to_wstring(info.divider) : L"—"};
        for (int i = 0; i < 5; ++i) {
            const auto field = control(firstDetail + i);
            if (read(field) == values[i]) continue;
            DWORD start{}, end{};
            SendMessageW(field, EM_GETSEL, reinterpret_cast<WPARAM>(&start), reinterpret_cast<LPARAM>(&end));
            SetWindowTextW(field, values[i].c_str());
            const auto length = static_cast<DWORD>(values[i].size());
            SendMessageW(field, EM_SETSEL, std::min(start, length), std::min(end, length));
        }
    }
    void renderInfo(const Info& info) {
        const auto& net = pending_ ? *pending_ : info.network;
        renderDeviceDetails();
        filling_ = true;
        auto fill = [&](int id, const std::wstring& value) {
            if (dirty_.contains(id) && matchesCurrent(id)) {
                dirty_.erase(id);
                InvalidateRect(control(id), nullptr, TRUE);
            }
            if (!dirty_.contains(id) && editing_ != id) set(id, value);
        };
        fill(newIp, formatIp(net.endpoint.ip));
        fill(newPort, std::to_wstring(net.endpoint.port));
        fill(gateway, formatIp(net.gateway));
        fill(mask, formatIp(net.mask));
        fill(mac, formatHex(net.mac));
        fill(rate, info.divider ? formatRate(info.divider) : L"");
        if (!dirty_.contains(range))
            choose(range, (info.range == 1 || info.range == 2) ? info.range - 1 : -1);
        filling_ = false;
    }
    void renderHit(const Hit& result) {
        for (auto& hit : hits_) {
            if (hit.target.endpoint == result.target.endpoint && hit.target.adapter.key == result.target.adapter.key &&
                hit.info.network.mac == result.info.network.mac) {
                if (!hit.target.directed || result.target.directed) hit = result;
                return;
            }
        }
        const int index = static_cast<int>(hits_.size());
        hits_.push_back(result);
        requestColumnFit();
        auto endpoint = formatEndpoint(result.target.endpoint);
        LVITEMW item{};
        item.mask = LVIF_TEXT;
        item.iItem = index;
        item.pszText = endpoint.data();
        ListView_InsertItem(control(results), &item);
        auto address = formatHex(result.info.network.mac);
        auto name = result.target.adapter.name;
        auto identityText = formatHex(result.info.id);
        ListView_SetItemText(control(results), index, 1, address.data());
        ListView_SetItemText(control(results), index, 2, name.data());
        ListView_SetItemText(control(results), index, 3, identityText.data());
    }
    void events() {
        const auto startingPhase = phase_;
        const bool priorScanning = scanning_, priorStopping = stopping_;
        const bool priorReady = current_.has_value(), priorNetworkDirty = networkDirty();
        bool progressChanged = false;
        for (const auto& event : session_->drain()) {
            switch (event.kind) {
            case EventKind::state:
                phase_ = event.phase;
                if (phase_ == Phase::connecting || phase_ == Phase::offline || phase_ == Phase::restartPending)
                    awaitingConnection_ = false;
                if (phase_ == Phase::ready || phase_ == Phase::restartPending)
                    retryTarget_.reset();
                linkPath_ = event.path;
                statusText_ = event.text;
                statusError_ = (phase_ == Phase::offline &&
                                statusText_.find(L"未连接 / Disconnected") == std::wstring::npos &&
                                statusText_.find(L"已断开或取消 / Disconnected or cancelled") == std::wstring::npos) ||
                               (phase_ == Phase::ready && (
                                statusText_.find(L"无效") != std::wstring::npos ||
                                statusText_.find(L"失败") != std::wstring::npos ||
                                statusText_.find(L"超时") != std::wstring::npos ||
                                statusText_.find(L"不符") != std::wstring::npos ||
                                statusText_.find(L"已被使用") != std::wstring::npos ||
                                statusText_.find(L"invalid") != std::wstring::npos ||
                                statusText_.find(L"Invalid") != std::wstring::npos ||
                                statusText_.find(L"failed") != std::wstring::npos ||
                                statusText_.find(L"timed out") != std::wstring::npos ||
                                statusText_.find(L"mismatch") != std::wstring::npos ||
                                statusText_.find(L"in use") != std::wstring::npos));
                renderStatus();
                if (phase_ == Phase::offline) clearDevice();
                break;
            case EventKind::snapshot: {
                if (awaitingConnection_) break; // A last poll can be queued before the connection starts.
                SYSTEMTIME now{};
                GetLocalTime(&now);
                wchar_t clock[12]{};
                std::swprintf(clock, 12, L"%02u:%02u:%02u", now.wHour, now.wMinute, now.wSecond);
                readTime_ = clock;
                clearApplied(event.applied);
                current_ = event.info;
                currentTarget_ = event.target;
                renderInfo(*current_);
                break;
            }
            case EventKind::hit: renderHit(*event.hit); break;
            case EventKind::networkPending:
                if (event.verified && !event.pending && pending_ && previous_) {
                    for (std::size_t i = 0; i < hits_.size(); ++i) {
                        auto& hit = hits_[i];
                        if (hit.target.endpoint != previous_->endpoint || hit.target.adapter.key != event.adapterKey ||
                            (hit.info.network.mac != previous_->mac && hit.info.network.mac != pending_->mac)) continue;
                        hit.target.endpoint = pending_->endpoint;
                        hit.target.subnet = {pending_->endpoint.ip & prefixMask(24), 24};
                        hit.info.network = *pending_;
                        hit.target.expectedMac = pending_->mac;
                        hit.target.directed = event.directed;
                        auto endpoint = formatEndpoint(hit.target.endpoint);
                        auto address = formatHex(hit.info.network.mac);
                        ListView_SetItemText(control(results), static_cast<int>(i), 0, endpoint.data());
                        ListView_SetItemText(control(results), static_cast<int>(i), 1, address.data());
                    }
                    set(host, formatIp(pending_->endpoint.ip));
                    set(port, std::to_wstring(pending_->endpoint.port));
                }
                if (event.pending && event.previous && event.applied == flag(Field::mac) &&
                    event.pending->endpoint == event.previous->endpoint) {
                    for (std::size_t i = 0; i < hits_.size(); ++i) {
                        auto& hit = hits_[i];
                        if (hit.target.endpoint != event.previous->endpoint || hit.target.adapter.key != event.adapterKey ||
                            hit.info.network.mac != event.previous->mac) continue;
                        hit.info.network.mac = event.pending->mac;
                        hit.target.expectedMac = event.pending->mac;
                        auto address = formatHex(event.pending->mac);
                        ListView_SetItemText(control(results), static_cast<int>(i), 1, address.data());
                    }
                }
                pending_ = event.pending;
                previous_ = event.previous;
                clearApplied(event.applied);
                if (current_) renderInfo(*current_);
                break;
            case EventKind::progress:
                progress_ = event.progress;
                progress_.found = static_cast<unsigned>(hits_.size());
                scanning_ = !progress_.finished;
                if (!scanning_) stopping_ = false;
                progressChanged = true;
                break;
            }
        }
        if (progressChanged) renderProgress();
        if (startingPhase != phase_ || priorScanning != scanning_ || priorStopping != stopping_ ||
            priorReady != current_.has_value() || priorNetworkDirty != networkDirty()) enable();
    }
    void clearApplied(Fields fields) {
        constexpr int ids[]{newIp, newPort, gateway, mask, mac, range, rate};
        for (int i = 0; i < 7; ++i) {
            if ((fields & (1u << i)) && dirty_.erase(ids[i]) && ids[i] != range)
                InvalidateRect(control(ids[i]), nullptr, TRUE);
        }
    }
    void clearDirty() {
        editing_ = 0;
        for (int id : dirty_)
            if (id != range) InvalidateRect(control(id), nullptr, TRUE);
        dirty_.clear();
    }
    void clearDevice() {
        current_.reset();
        currentTarget_.reset();
        clearDirty();
        renderDeviceDetails();
        if (pending_) return;
        for (int id : {newIp, newPort, gateway, mask, mac, rate}) set(id, L"");
        choose(range, -1);
    }
    bool matchesCurrent(int id) const {
        if (!current_) return false;
        const auto& net = pending_ ? *pending_ : current_->network;
        const auto text = read(control(id));
        switch (id) {
        case newIp: return parseIp(text) == net.endpoint.ip;
        case newPort: return portNumber(text) == net.endpoint.port;
        case gateway: return parseIp(text) == net.gateway;
        case mask: return parseIp(text) == net.mask;
        case mac: return parseMac(text) == net.mac;
        case rate: return parseRate(text) == current_->divider;
        case range: return selection(range) == ((current_->range == 1 || current_->range == 2) ? current_->range - 1 : -1);
        default: return false;
        }
    }
    void submit(Job job, Phase next = Phase::busy) {
        phase_ = next;
        enable();
        session_->submit(std::move(job));
    }
    void findDevices() {
        if (scanning_) {
            stopping_ = true;
            session_->stopScan();
            enable();
            return;
        }
        const int a = selection(adapter);
        const auto p = portNumber(read(control(searchPort)));
        if (a < 0 || !p) {
            showError(L"请选择网卡并输入有效端口 / Select an adapter and a valid port");
            return;
        }
        const auto& selected = options_[a];
        std::vector<Subnet> ranges;
        if (selection(scope) == 0) ranges = recommendedSubnets(selected.binding.source);
        else if (selection(scope) == 1) {
            const unsigned prefix = std::clamp(selected.prefix, 24u, 32u);
            ranges.push_back({selected.binding.source & prefixMask(prefix), prefix});
        } else {
            auto value = parseSubnet(read(control(subnet)));
            if (!value || !validDeviceIp(value->first())) {
                showError(L"请输入 /24 至 /30 的 IPv4 网段 / Enter an IPv4 subnet from /24 to /30");
                return;
            }
            ranges.push_back(*value);
            set(subnet, formatIp(value->base) + L"/" + std::to_wstring(value->prefix));
        }
        if (statusError_ && phase_ == Phase::offline) {
            statusError_ = false;
            statusText_ = L"未连接 / Disconnected";
            renderStatus();
        }
        hits_.clear();
        ListView_DeleteAllItems(control(results));
        requestColumnFit();
        progress_ = {};
        scanning_ = true;
        enable();
        renderProgress();
        session_->startScan(selected, *p, std::move(ranges), scanSettings_);
    }
    void beginConnection(const Target& target) {
        set(host, formatIp(target.endpoint.ip));
        set(port, std::to_wstring(target.endpoint.port));
        retryTarget_ = target.expectedMac ? std::optional{target} : std::nullopt;
        awaitingConnection_ = true;
        submit(Job{Action::connect, target}, Phase::connecting);
        clearDevice();
        linkPath_ = LinkPath::none;
        statusText_ = L"正在连接 / Connecting";
        statusError_ = false;
        renderStatus();
    }
    void activateHit(int index) {
        if (index < 0 || static_cast<std::size_t>(index) >= hits_.size()) return;
        const auto& hit = hits_[index];
        if (currentTarget_ && currentTarget_->endpoint == hit.target.endpoint &&
            currentTarget_->expectedMac == hit.info.network.mac &&
            (currentTarget_->adapter.key.empty() || currentTarget_->adapter.key == hit.target.adapter.key))
            return;
        if (phase_ == Phase::restartPending) {
            showError(L"网络设置已暂存，请先重启生效再切换设备 / Restart to apply the staged network settings before switching devices");
            return;
        }
        if (phase_ != Phase::offline && phase_ != Phase::ready) return;
        if (!dirty_.empty()) {
            showError(L"当前设备有未应用的修改，请先应用或恢复原值再切换设备 / Apply the current device's changes or restore their original values before switching devices");
            return;
        }
        auto target = hit.target;
        target.expectedMac = hit.info.network.mac;
        beginConnection(target);
    }
    void connectDevice() {
        const auto ip = parseIp(read(control(host)));
        const auto p = portNumber(read(control(port)));
        if (!ip || !validDeviceIp(*ip) || !p) {
            showError(L"请输入有效 IPv4 地址和端口 / Enter a valid IPv4 address and port");
            return;
        }
        Target target{{*ip, *p}, {}, {}};
        const int hit = ListView_GetNextItem(control(results), -1, LVNI_SELECTED);
        if (hit >= 0 && static_cast<std::size_t>(hit) < hits_.size() && hits_[hit].target.endpoint == target.endpoint) {
            target = hits_[hit].target;
        } else if (retryTarget_ && retryTarget_->endpoint == target.endpoint) {
            target = *retryTarget_;
        } else {
            const int a = selection(adapter);
            if (a >= 0 && (elevated_ ||
                (*ip & prefixMask(options_[a].prefix)) == (options_[a].binding.source & prefixMask(options_[a].prefix)))) {
                target.adapter = options_[a];
                target.subnet = {*ip & prefixMask(24), 24};
                if (selection(scope) == 2) {
                    const auto chosen = parseSubnet(read(control(subnet)));
                    if (chosen && chosen->contains(*ip)) target.subnet = *chosen;
                }
            }
        }
        beginConnection(target);
    }
    void applyNetwork() {
        const auto ip = parseIp(read(control(newIp)));
        const auto p = portNumber(read(control(newPort)));
        const auto gw = parseIp(read(control(gateway)));
        const auto mk = parseIp(read(control(mask)));
        const bool editMac = dirty_.contains(mac);
        const auto addr = editMac ? parseMac(read(control(mac))) : std::optional{current_->network.mac};
        if (!ip || !p || !gw || !mk || !addr || !validNetwork({{*ip, *p}, *gw, *mk, *addr})) {
            showError(L"请检查 IP、端口、网关、掩码和 MAC / Check the IP, port, gateway, mask and MAC");
            return;
        }
        Job job{Action::network};
        job.network = {{*ip, *p}, *gw, *mk, *addr};
        job.fields = editMac ? flag(Field::mac) : 0;
        submit(job);
    }
    void restartDevice() {
        if (!current_) return;
        auto endpoint = pending_ ? pending_->endpoint : current_->network.endpoint;
        set(host, formatIp(endpoint.ip));
        set(port, std::to_wstring(endpoint.port));
        submit(Job{Action::restart}, Phase::restarting);
    }
    void action(int id, int notification) {
        if (id == chinese || id == english) {
            english_ = id == english;
            language();
            return;
        }
        if (id == searchSettings) {
            if (scanDialog(hwnd_, english_, scanSettings_)) {
                savePreference(L"ScanWorkers", std::to_wstring(scanSettings_.concurrency));
                savePreference(L"ScanIntervalMs", std::to_wstring(scanSettings_.intervalMs));
            }
            return;
        }
        if (id == refreshAdapters) {
            if (scanning_) return;
            const int cur = selection(adapter);
            const std::wstring currentKey = (cur >= 0 && cur < static_cast<int>(options_.size()))
                ? options_[cur].key : preference(L"Adapter");
            const Ip source = cur >= 0 && cur < static_cast<int>(options_.size()) ? options_[cur].binding.source : 0;
            populateAdapters(currentKey, source);
            enable();
            return;
        }
        if (id == about) { aboutDialog(hwnd_, english_, update_); return; }
        if (id == IDOK) {
            HWND focus = GetFocus();
            if (!focus) return;
            HWND parent = GetParent(focus);
            const int targetId = parent == hwnd_ ? GetDlgCtrlID(focus) : (parent ? GetDlgCtrlID(parent) : 0);
            switch (targetId) {
            case adapter:
            case scope:
            case subnet:
            case searchPort:
                if (!scanning_ && IsWindowEnabled(control(search))) findDevices();
                break;
            case results:
                if (phase_ == Phase::offline) {
                    const int index = ListView_GetNextItem(control(results), -1, LVNI_SELECTED);
                    if (index >= 0 && static_cast<std::size_t>(index) < hits_.size()) {
                        set(host, formatIp(hits_[index].target.endpoint.ip));
                        set(port, std::to_wstring(hits_[index].target.endpoint.port));
                        connectDevice();
                    }
                }
                break;
            case host:
            case port:
                if (phase_ == Phase::offline) connectDevice();
                break;
            case newIp:
            case newPort:
            case gateway:
            case mask:
            case mac:
                if (IsWindowEnabled(control(networkApply))) action(networkApply, BN_CLICKED);
                break;
            case range:
                if (IsWindowEnabled(control(rangeApply))) action(rangeApply, BN_CLICKED);
                break;
            case rate:
                if (IsWindowEnabled(control(rateApply))) action(rateApply, BN_CLICKED);
                break;
            }
            return;
        }
        if (id == adapter && notification == CBN_SELCHANGE && selection(adapter) >= 0) {
            const auto& selected = options_[selection(adapter)];
            savePreference(L"Adapter", selected.key);
            savePreference(L"AdapterSource", formatIp(selected.binding.source));
        }
        if (id == scope && notification == CBN_SELCHANGE) { arrange(); return; }
        if (notification == EN_KILLFOCUS && editing_ == id) {
            editing_ = 0;
            if (current_) renderInfo(*current_);
        }
        const bool edited = ((id >= newIp && id <= mac) || id == rate) && notification == EN_CHANGE;
        if (edited || (id == range && notification == CBN_SELCHANGE)) {
            if (!filling_ && current_ && phase_ == Phase::ready) {
                if (edited && GetFocus() == control(id)) editing_ = id;
                const bool wasDirty = dirty_.contains(id);
                if (matchesCurrent(id)) dirty_.erase(id);
                else dirty_.insert(id);
                if (wasDirty != dirty_.contains(id) && id != range)
                    InvalidateRect(control(id), nullptr, TRUE);
                enable();
            }
            return;
        }
        if (notification != BN_CLICKED) return;
        switch (id) {
        case search: findDevices(); break;
        case connect:
            if (phase_ == Phase::offline) connectDevice();
            else if (phase_ == Phase::ready || phase_ == Phase::restartPending) session_->cancel();
            break;
        case restart: if (phase_ == Phase::ready) restartDevice(); break;
        case restore: {
            if (phase_ != Phase::ready || !current_) break;
            const auto board = *current_;
            auto fields = restoreDialog(hwnd_, english_);
            if (fields && phase_ == Phase::ready && current_ && current_->id == board.id &&
                current_->network == board.network && current_->boot == board.boot) {
                Job job{Action::restore};
                job.fields = fields;
                submit(job);
            }
            break;
        }
        case networkApply:
            if (phase_ == Phase::restartPending) restartDevice();
            else if (phase_ == Phase::ready && current_) applyNetwork();
            break;
        case rangeApply: {
            const int item = selection(range);
            if (item < 0) showError(L"请选择量程 / Select a range");
            else { dirty_.erase(range); submit(Job{Action::range, {}, static_cast<std::uint16_t>(item + 1)}); }
            break;
        }
        case rateApply: {
            const auto value = parseRate(read(control(rate)));
            if (!value) showError(L"请输入有效采样率（约 1.984–200 kS/s） / Enter a valid sample rate");
            else { dirty_.erase(rate); submit(Job{Action::rate, {}, *value}); }
            break;
        }
        }
    }
    LRESULT dispatch(UINT message, WPARAM wparam, LPARAM lparam) {
        switch (message) {
        case WM_CREATE: create(); return 0;
        case WM_COMMAND: action(LOWORD(wparam), HIWORD(wparam)); return 0;
        case WM_ENTERSIZEMOVE: sizeLoop_ = true; return 0;
        case WM_EXITSIZEMOVE:
            sizeLoop_ = false;
            endResize();
            if (displayCheckPending_) checkWorkAreas();
            return 0;
        case WM_SIZE:
            if (applyingDpiBounds_) return 0;
            if (sizeLoop_ && !sizing_ && !arranging_ && wparam == SIZE_RESTORED) beginResize();
            arrange();
            return 0;
        case revealFocus: reveal(reinterpret_cast<HWND>(wparam)); return 0;
        case WM_HSCROLL: scrollBar(SB_HORZ, LOWORD(wparam)); return 0;
        case WM_VSCROLL: scrollBar(SB_VERT, LOWORD(wparam)); return 0;
        case WM_MOUSEWHEEL:
        case WM_MOUSEHWHEEL: {
            const bool horizontal = message == WM_MOUSEHWHEEL || (GET_KEYSTATE_WPARAM(wparam) & MK_SHIFT);
            auto& remainder = horizontal ? wheelX_ : wheelY_;
            remainder += GET_WHEEL_DELTA_WPARAM(wparam);
            UINT lines = 3;
            SystemParametersInfoW(SPI_GETWHEELSCROLLLINES, 0, &lines, 0);
            const int steps = remainder / WHEEL_DELTA;
            remainder %= WHEEL_DELTA;
            if (!steps || !lines) return 0;
            RECT client{}; GetClientRect(hwnd_, &client);
            const int amount = lines == WHEEL_PAGESCROLL ? (horizontal ? client.right : client.bottom) : scale(24) * lines;
            (horizontal ? scroll_.x : scroll_.y) += (message == WM_MOUSEHWHEEL ? steps : -steps) * amount;
            arrange();
            return 0;
        }
        case WM_DISPLAYCHANGE:
            queueDisplayCheck();
            return DefWindowProcW(hwnd_, message, wparam, lparam);
        case checkDisplayAreas: checkWorkAreas(); return 0;
        case WM_PAINT: {
            PAINTSTRUCT paint{};
            HDC dc = BeginPaint(hwnd_, &paint);
            paintSections(dc);
            paintResizeCombos(dc);
            EndPaint(hwnd_, &paint);
            return 0;
        }
        case WM_PRINTCLIENT:
            DefWindowProcW(hwnd_, message, wparam, lparam);
            paintSections(reinterpret_cast<HDC>(wparam));
            paintResizeCombos(reinterpret_cast<HDC>(wparam));
            return 0;
        case fitColumns:
            resizeColumns();
            if (sizing_)
                RedrawWindow(hwnd_, nullptr, nullptr, RDW_UPDATENOW | RDW_ALLCHILDREN);
            return 0;
        case WM_TIMER:
            if (wparam == restartCueTimer && cueVisible_) {
                cueBright_ = !cueBright_;
                InvalidateRect(control(networkApply), nullptr, FALSE);
            }
            return 0;
        case WM_SETTINGCHANGE:
            if (wparam == SPI_SETWORKAREA) {
                queueDisplayCheck();
                return DefWindowProcW(hwnd_, message, wparam, lparam);
            }
            [[fallthrough]];
        case WM_THEMECHANGED:
            refreshContrast();
            menuColors();
            if (font_) fontAndLayout(dpi_);
            updateRestartCue(true);
            return DefWindowProcW(hwnd_, message, wparam, lparam);
        case WM_SYSCOLORCHANGE:
            refreshContrast();
            if (sizing_) refreshResizeTheme();
            updateRestartCue(true);
            menuColors();
            DeleteObject(dirtyBrush_);
            DeleteObject(infoBrush_);
            dirtyBrush_ = CreateSolidBrush(RGB(255, 250, 232));
            infoBrush_ = CreateSolidBrush(RGB(246, 248, 250));
            SendMessageW(control(progressStill), PBM_SETBARCOLOR, 0, GetSysColor(COLOR_GRAYTEXT));
            DrawMenuBar(hwnd_);
            RedrawWindow(hwnd_, nullptr, nullptr, RDW_INVALIDATE | RDW_ERASE | RDW_ALLCHILDREN);
            return 0;
        case WM_CTLCOLORSTATIC: {
            if (highContrast()) return DefWindowProcW(hwnd_, message, wparam, lparam);
            auto dc = reinterpret_cast<HDC>(wparam);
            const int id = GetDlgCtrlID(reinterpret_cast<HWND>(lparam));
            if (id >= firstDetail && id < firstDetail + 5) {
                SetBkColor(dc, RGB(246, 248, 250));
                SetTextColor(dc, RGB(52, 62, 74));
                return reinterpret_cast<LRESULT>(infoBrush_);
            }
            SetBkColor(dc, GetSysColor(COLOR_BTNFACE));
            COLORREF color = GetSysColor(COLOR_WINDOWTEXT);
            if (id == searchTitle || id == configTitle) color = RGB(24, 56, 102);
            else if (id == progressText) color = RGB(90, 98, 110);
            SetTextColor(dc, color);
            return reinterpret_cast<LRESULT>(GetSysColorBrush(COLOR_BTNFACE));
        }
        case WM_CTLCOLOREDIT: {
            if (highContrast()) return DefWindowProcW(hwnd_, message, wparam, lparam);
            auto editHwnd = reinterpret_cast<HWND>(lparam);
            const int id = GetDlgCtrlID(editHwnd);
            if (dirty_.contains(id) && IsWindowEnabled(editHwnd)) {
                auto dc = reinterpret_cast<HDC>(wparam);
                SetBkColor(dc, RGB(255, 250, 232));
                SetTextColor(dc, GetSysColor(COLOR_WINDOWTEXT));
                return reinterpret_cast<LRESULT>(dirtyBrush_);
            }
            return DefWindowProcW(hwnd_, message, wparam, lparam);
        }
        case WM_DPICHANGED: {
            const auto suggested = *reinterpret_cast<const RECT*>(lparam);
            fontAndLayout(HIWORD(wparam), &suggested);
            return 0;
        }
        case WM_NOTIFY: {
            const auto* note = reinterpret_cast<NMHDR*>(lparam);
            if (note->idFrom == networkApply && note->code == NM_CUSTOMDRAW)
                return drawRestartCue(*reinterpret_cast<NMCUSTOMDRAW*>(lparam));
            if (note->idFrom == results) {
                if (note->code == NM_DBLCLK) {
                    activateHit(reinterpret_cast<const NMITEMACTIVATE*>(lparam)->iItem);
                } else if (note->code == NM_RETURN) {
                    activateHit(ListView_GetNextItem(control(results), -1, LVNI_SELECTED));
                } else if (note->code == LVN_ITEMCHANGED && phase_ == Phase::offline) {
                    const int index = ListView_GetNextItem(control(results), -1, LVNI_SELECTED);
                    if (index >= 0 && static_cast<std::size_t>(index) < hits_.size()) {
                        set(host, formatIp(hits_[index].target.endpoint.ip));
                        set(port, std::to_wstring(hits_[index].target.endpoint.port));
                    }
                } else if (note->code == NM_CUSTOMDRAW) {
                    auto* cd = reinterpret_cast<NMLVCUSTOMDRAW*>(lparam);
                    if (cd->nmcd.dwDrawStage == CDDS_PREPAINT)
                        return CDRF_NOTIFYITEMDRAW | CDRF_NOTIFYPOSTPAINT;
                    if (cd->nmcd.dwDrawStage == CDDS_ITEMPREPAINT) {
                        if (!highContrast() && (cd->nmcd.dwItemSpec & 1))
                            cd->clrTextBk = RGB(247, 249, 252);
                        return CDRF_NEWFONT;
                    }
                    if (cd->nmcd.dwDrawStage == CDDS_POSTPAINT && ListView_GetItemCount(control(results)) == 0) {
                        RECT area{};
                        GetClientRect(control(results), &area);
                        HWND header = ListView_GetHeader(control(results));
                        if (header) {
                            RECT hRect{};
                            GetWindowRect(header, &hRect);
                            area.top += hRect.bottom - hRect.top;
                        }
                        if (area.bottom > area.top + scale(8)) {
                            HGDIOBJ oldFont = SelectObject(cd->nmcd.hdc, font_);
                            const int oldMode = SetBkMode(cd->nmcd.hdc, TRANSPARENT);
                            const COLORREF oldColor = SetTextColor(cd->nmcd.hdc,
                                highContrast() ? GetSysColor(COLOR_GRAYTEXT) : RGB(120, 128, 138));
                            InflateRect(&area, -scale(16), -scale(8));
                            DrawTextW(cd->nmcd.hdc, emptyHint_.c_str(), -1, &area,
                                      DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS | DT_NOPREFIX);
                            SetTextColor(cd->nmcd.hdc, oldColor);
                            SetBkMode(cd->nmcd.hdc, oldMode);
                            SelectObject(cd->nmcd.hdc, oldFont);
                        }
                        return CDRF_DODEFAULT;
                    }
                }
            }
            return 0;
        }
        case changed: events(); return 0;
        case WM_CLOSE: {
            if (pending_ && appMessage(hwnd_, tr(L"有待验证的网络设置，仍要关闭？ / Close with pending network settings?").c_str(),
                tr(L"关闭 / Close").c_str(), true) != IDOK) return 0;
            DestroyWindow(hwnd_);
            return 0;
        }
        case WM_DESTROY: KillTimer(hwnd_, restartCueTimer); session_.reset(); PostQuitMessage(0); return 0;
        default: break;
        }
        return DefWindowProcW(hwnd_, message, wparam, lparam);
    }
    HWND hwnd_{}, tooltip_{};
    HFONT font_{}, sectionFont_{};
    std::array<std::wstring, 4> statusParts_;
    LinkPath linkPath_{};
    struct LayoutMetrics {
        int line{}, titleHeight{}, field{}, actionWidth{}, readWidth{}, labelWidth{}, listMinimum{};
        int adapterHeight{}, filterHeight{}, rangeHeight{}, verticalBar{}, horizontalBar{}, footerInset{};
        std::array<std::array<int, 2>, 2> titles{};
    } metrics_;
    std::array<HWND, lastControl + 1> handles_{};
    std::array<std::optional<RECT>, lastControl + 1> placements_;
    std::array<std::array<int, 3>, 2> scrollbar_{};
    SIZE footerClient_{};
    std::array<int, 5> footerParts_{};
    int footerHeight_{}, columnWidth_{-1};
    bool highContrast_{}, customVisible_{true}, columnFitPending_{};
    HBRUSH dirtyBrush_{}, infoBrush_{};
    RECT frames_[2]{};
    int middleX_{}, editing_{};
    UINT dpi_{96};
    SIZE minimum_{baseWidth, baseHeight};
    POINT scroll_{};
    int wheelX_{}, wheelY_{};
    std::array<ComboPreview, 3> resizeCombos_{{{adapter, {}}, {scope, {}}, {range, {}}}};
    HTHEME resizeTheme_{};
    bool arranging_{}, sizeLoop_{}, sizing_{};
    bool elevated_{}, english_{}, scanning_{}, stopping_{}, filling_{}, statusError_{};
    NetworkService* service_{};
    ScanSettings scanSettings_{};
    HMENU settingsMenu_{}, languageMenu_{}, helpMenu_{};
    AboutActions& update_;
    Session::OpenDevice openDevice_;
    std::set<int> dirty_;
    ScanProgress progress_;
    int visibleProgress_{};
    std::wstring emptyHint_, readTime_, statusText_{L"未连接 / Disconnected"};
    Phase phase_{Phase::offline};
    bool cueVisible_{}, cueBright_{}, awaitingConnection_{};
    bool applyingDpiBounds_{}, displayCheckPending_{};
    std::vector<RECT> workAreas_;
    std::vector<Item> items_;
    std::vector<Adapter> options_;
    std::vector<Hit> hits_;
    std::optional<Info> current_;
    std::optional<Target> currentTarget_, retryTarget_;
    std::optional<Network> pending_, previous_;
    std::unique_ptr<Session> session_;
};
}

RECT e1682::centerWindowInWorkArea(RECT window, RECT work) {
    const LONG width = std::min(window.right - window.left, work.right - work.left);
    const LONG height = std::min(window.bottom - window.top, work.bottom - work.top);
    const LONG x = work.left + (work.right - work.left - width) / 2;
    const LONG y = work.top + (work.bottom - work.top - height) / 2;
    return {x, y, x + width, y + height};
}

std::optional<POINT> e1682::windowRecoveryOrigin(RECT outer, RECT caption, std::span<const RECT> previous,
                                                  std::span<const RECT> current, RECT destination) {
    if (IsRectEmpty(&outer) || IsRectEmpty(&caption) || IsRectEmpty(&destination) || current.empty()) return {};
    const auto accessible = [&](std::span<const RECT> areas) {
        return std::ranges::any_of(areas, [&](const RECT& area) {
            RECT visible{};
            return IntersectRect(&visible, &caption, &area) != FALSE;
        });
    };
    if (!accessible(previous) || accessible(current)) return {};
    const auto centered = centerWindowInWorkArea(outer, destination);
    return POINT{centered.left, centered.top};
}

int e1682::runWindow(HINSTANCE instance, int show, bool elevated, NetworkService* service, AboutActions& update,
                     Session::OpenDevice openDevice) {
    INITCOMMONCONTROLSEX controls{sizeof(controls), ICC_LISTVIEW_CLASSES | ICC_STANDARD_CLASSES | ICC_PROGRESS_CLASS | ICC_LINK_CLASS | ICC_BAR_CLASSES};
    InitCommonControlsEx(&controls);
    WNDCLASSEXW type{};
    type.cbSize = sizeof(type);
    type.lpfnWndProc = Window::procedure;
    type.hInstance = instance;
    type.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    const auto dpi = GetDpiForSystem();
    type.hIcon = appIcon(GetSystemMetricsForDpi(SM_CXICON, dpi));
    type.hIconSm = appIcon(GetSystemMetricsForDpi(SM_CXSMICON, dpi));
    type.hbrBackground = reinterpret_cast<HBRUSH>(COLOR_BTNFACE + 1);
    type.lpszClassName = windowClass;
    if (!RegisterClassExW(&type)) return 1;
    Window window(elevated, service, update, std::move(openDevice));
    RECT rect{0, 0, MulDiv(baseWidth, dpi, 96), MulDiv(baseHeight, dpi, 96)};
    AdjustWindowRectExForDpi(&rect, WS_OVERLAPPEDWINDOW, TRUE, 0, dpi);
    POINT cursor{};
    GetCursorPos(&cursor);
    MONITORINFO monitor{};
        monitor.cbSize = sizeof(monitor);
    GetMonitorInfoW(MonitorFromPoint(cursor, MONITOR_DEFAULTTOPRIMARY), &monitor);
    HWND hwnd = CreateWindowExW(0, windowClass,
        L"E1682 配置工具",
        WS_OVERLAPPEDWINDOW | WS_CLIPCHILDREN, monitor.rcWork.left, monitor.rcWork.top, rect.right - rect.left,
        rect.bottom - rect.top, nullptr, nullptr, instance, &window);
    if (!hwnd) return 1;
    window.centerAtStartup(monitor.rcWork);
    ShowWindow(hwnd, show);
    MSG message{};
    int result;
    while ((result = GetMessageW(&message, nullptr, 0, 0)) > 0) {
        if (!IsDialogMessageW(hwnd, &message)) {
            TranslateMessage(&message);
            DispatchMessageW(&message);
        }
    }
    return result < 0 ? 1 : static_cast<int>(message.wParam);
}
