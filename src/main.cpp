#include "session.hpp"

#include <commctrl.h>
#include <shellapi.h>
#include <algorithm>
#include <cwchar>
#include <memory>

namespace {
using namespace e1682;
constexpr UINT changed = WM_APP + 1;
constexpr wchar_t windowClass[] = L"E1682ConfigWindow";
enum Control {
    adapter = 100, scope, subnet, searchPort, search, cross, results,
    host, port, connect, cancel, trust, status, currentNetwork, currentAdc, identity,
    newIp, newPort, gateway, mask, mac, unlock, networkApply, restart, recovery,
    range, rangeApply, rate, rateApply, rateActual
};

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
bool checked(HWND control) { return SendMessageW(control, BM_GETCHECK, 0, 0) == BST_CHECKED; }
std::wstring volts(unsigned value) {
    if (value == 1) return L"±5 V";
    if (value == 2) return L"±10 V";
    return L"未知 / Unknown (" + std::to_wstring(value) + L")";
}
bool isElevated() {
    HANDLE token{};
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &token)) return false;
    TOKEN_ELEVATION info{};
    DWORD length = 0;
    const bool ok = GetTokenInformation(token, TokenElevation, &info, sizeof(info), &length) &&
                    info.TokenIsElevated;
    CloseHandle(token);
    return ok;
}

class Window {
public:
    explicit Window(bool elevated) : elevated_(elevated) {}
    ~Window() { if (font_) DeleteObject(font_); }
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
    struct Placement { HWND handle; int x, y, w, h; bool stretch; };
    HWND control(int id) const { return GetDlgItem(hwnd_, id); }
    void set(int id, const std::wstring& value) { SetWindowTextW(control(id), value.c_str()); }
    void showError(const wchar_t* message) { set(status, message); }

    void add(int id, const wchar_t* kind, const wchar_t* text, DWORD styles,
             int x, int y, int width, int height, bool stretch = false, DWORD extended = 0) {
        HWND item = CreateWindowExW(extended, kind, text, WS_CHILD | WS_VISIBLE | styles,
                                    0, 0, 0, 0, hwnd_,
                                    reinterpret_cast<HMENU>(static_cast<INT_PTR>(id)),
                                    GetModuleHandleW(nullptr), nullptr);
        layout_.push_back({item, x, y, width, height, stretch});
    }
    void label(const wchar_t* text, int x, int y, int width) {
        add(0, L"STATIC", text, SS_LEFT, x, y, width, 22);
    }
    void edit(int id, const wchar_t* text, int x, int y, int width, bool readonly = false) {
        add(id, L"EDIT", text, WS_TABSTOP | ES_AUTOHSCROLL | (readonly ? ES_READONLY : 0),
            x, y, width, 25, false, WS_EX_CLIENTEDGE);
        SendMessageW(control(id), EM_SETLIMITTEXT, 64, 0);
    }
    void button(int id, const wchar_t* text, int x, int y, int width) {
        add(id, L"BUTTON", text, WS_TABSTOP | BS_PUSHBUTTON, x, y, width, 27);
    }
    void combo(int id, int x, int y, int width) {
        add(id, L"COMBOBOX", L"", WS_TABSTOP | CBS_DROPDOWNLIST | WS_VSCROLL, x, y, width, 220);
    }
    void option(int id, const wchar_t* text) {
        SendMessageW(control(id), CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(text));
    }
    void choose(int id, int index) { SendMessageW(control(id), CB_SETCURSEL, index, 0); }
    int selection(int id) { return static_cast<int>(SendMessageW(control(id), CB_GETCURSEL, 0, 0)); }

    void create() {
        label(L"设备搜索 / Device discovery", 16, 14, 285);
        combo(adapter, 16, 41, 205);
        combo(scope, 230, 41, 160);
        edit(subnet, L"192.168.1.0/24", 400, 41, 136);
        label(L"搜索端口 / Port", 546, 14, 137);
        edit(searchPort, L"6000", 546, 41, 61);
        button(search, L"搜索 / Find", 616, 40, 92);
        button(cross, L"跨网段 / Cross-subnet", 715, 40, 178);
        add(results, WC_LISTVIEWW, L"", WS_TABSTOP | LVS_REPORT | LVS_SINGLESEL,
            16, 75, 877, 119, true, WS_EX_CLIENTEDGE);
        ListView_SetExtendedListViewStyle(control(results), LVS_EX_FULLROWSELECT | LVS_EX_DOUBLEBUFFER);
        const wchar_t* headers[] = {L"地址 / Endpoint", L"MAC", L"网卡 / Adapter", L"设备识别 / Identification"};
        for (int i = 0; i < 4; ++i) {
            LVCOLUMNW column{};
            column.mask = LVCF_TEXT;
            column.pszText = const_cast<wchar_t*>(headers[i]);
            ListView_InsertColumn(control(results), i, &column);
        }
        label(L"设备 IP / Device IP", 16, 211, 145);
        edit(host, L"192.168.1.250", 16, 234, 150);
        label(L"端口 / Port", 178, 211, 90);
        edit(port, L"6000", 178, 234, 67);
        button(connect, L"连接 / Connect", 258, 233, 135);
        button(cancel, L"断开或取消 / Disconnect or cancel", 404, 233, 238);
        add(trust, L"BUTTON", L"确认设备型号 / Confirm model", WS_TABSTOP | BS_AUTOCHECKBOX,
            653, 233, 235, 26);
        add(status, L"STATIC", L"未连接 / Disconnected", SS_NOPREFIX, 16, 274, 877, 36, true);
        add(currentNetwork, L"STATIC", L"", SS_NOPREFIX, 16, 307, 877, 23, true);
        add(currentAdc, L"STATIC", L"", SS_NOPREFIX, 16, 332, 877, 23, true);
        add(identity, L"STATIC", L"", SS_NOPREFIX, 16, 357, 877, 23, true);

        label(L"网络设置 / Network settings", 16, 391, 300);
        const wchar_t* names[] = {L"IP 地址 / IP address", L"端口 / Port",
                                  L"网关 / Gateway", L"掩码 / Subnet mask", L"MAC 地址 / MAC address"};
        const int fields[] = {newIp, newPort, gateway, mask, mac};
        const int left[] = {16, 176, 262, 420, 580};
        const int width[] = {145, 74, 145, 145, 172};
        for (int i = 0; i < 5; ++i) {
            label(names[i], left[i], 419, width[i]);
            edit(fields[i], L"", left[i], 443, width[i], fields[i] == mac);
        }
        add(unlock, L"BUTTON", L"解锁 MAC / Unlock", WS_TABSTOP | BS_AUTOCHECKBOX,
            760, 443, 143, 25);
        button(networkApply, L"应用网络 / Apply network", 16, 480, 192);
        button(restart, L"重启 / Restart", 220, 480, 133);
        add(recovery, L"EDIT", L"", ES_AUTOHSCROLL | ES_READONLY | WS_TABSTOP,
            365, 481, 528, 25, true, WS_EX_CLIENTEDGE);
        SendMessageW(control(recovery), EM_SETLIMITTEXT, 1024, 0);
        label(L"输入量程 / Input range", 16, 527, 192);
        combo(range, 16, 552, 110);
        option(range, L"±5 V");
        option(range, L"±10 V");
        button(rangeApply, L"应用 / Apply", 137, 551, 100);
        label(L"采样率 / Sample rate (kS/s)", 277, 527, 240);
        edit(rate, L"", 277, 552, 123);
        button(rateApply, L"应用 / Apply", 411, 551, 104);
        add(rateActual, L"STATIC", L"", SS_NOPREFIX, 532, 554, 361, 24, true);

        options_ = adapters();
        for (const auto& item : options_)
            option(adapter, (item.name + L" · " + formatIp(item.binding.source)).c_str());
        if (!options_.empty()) choose(adapter, 0);
        option(scope, L"本网段 / Local");
        option(scope, L"出厂网段 / Factory");
        option(scope, L"指定网段 / Custom");
        choose(scope, 0);
        if (elevated_) ShowWindow(control(cross), SW_HIDE);
        fontAndLayout(GetDpiForWindow(hwnd_));
        session_ = std::make_unique<Session>(elevated_, [this] { PostMessageW(hwnd_, changed, 0, 0); });
        enable();
    }
    void fontAndLayout(UINT dpi) {
        dpi_ = dpi ? dpi : 96;
        HFONT old = font_;
        NONCLIENTMETRICSW m{sizeof(m)};
        SystemParametersInfoForDpi(SPI_GETNONCLIENTMETRICS, sizeof(m), &m, 0, dpi_);
        font_ = CreateFontIndirectW(&m.lfMessageFont);
        for (auto& item : layout_) SendMessageW(item.handle, WM_SETFONT, reinterpret_cast<WPARAM>(font_), TRUE);
        if (old) DeleteObject(old);
        arrange();
    }
    int scale(int value) const { return MulDiv(value, dpi_, 96); }
    void arrange() {
        RECT rect{};
        GetClientRect(hwnd_, &rect);
        const int extra = std::max(0, static_cast<int>(rect.right) - scale(909));
        for (const auto& p : layout_)
            MoveWindow(p.handle, scale(p.x), scale(p.y), scale(p.w) + (p.stretch ? extra : 0),
                       scale(p.h), TRUE);
        const int widths[] = {191, 167, 225, 287};
        for (int i = 0; i < 4; ++i)
            ListView_SetColumnWidth(control(results), i, scale(widths[i]) + (i == 3 ? extra : 0));
    }
    void enable() {
        const bool offline = phase_ == Phase::offline;
        const bool ready = phase_ == Phase::ready;
        const bool writable = current_ && (current_->verifiedHardware() || verifiedOverride_);
        for (int id : {adapter, scope, searchPort, host, port, connect, trust, results})
            EnableWindow(control(id), offline);
        EnableWindow(control(search), offline && !options_.empty());
        EnableWindow(control(subnet), offline && selection(scope) == 2);
        EnableWindow(control(cross), offline);
        EnableWindow(control(cancel), !offline);
        for (int id : {newIp, newPort, gateway, mask, mac, unlock, range, rate})
            EnableWindow(control(id), ready && writable);
        for (int id : {networkApply, rangeApply, rateApply})
            EnableWindow(control(id), ready && writable);
        EnableWindow(control(restart), (ready || phase_ == Phase::restartPending) && writable);
        SendMessageW(control(mac), EM_SETREADONLY, !checked(control(unlock)), 0);
    }
    void lockMac() {
        SendMessageW(control(unlock), BM_SETCHECK, BST_UNCHECKED, 0);
        SendMessageW(control(mac), EM_SETREADONLY, TRUE, 0);
    }
    void renderInfo(const Info& info) {
        const auto& net = info.network;
        SYSTEMTIME time{};
        GetLocalTime(&time);
        wchar_t clock[12]{};
        std::swprintf(clock, 12, L"%02u:%02u:%02u", time.wHour, time.wMinute, time.wSecond);
        set(currentNetwork, L"当前网络 / Current network   " + formatEndpoint(net.endpoint) +
            L"     网关 / Gateway " + formatIp(net.gateway) + L"     掩码 / Mask " + formatIp(net.mask) +
            L"     MAC " + formatHex(net.mac));
        set(currentAdc, L"当前量程 / Range " + volts(info.range) + L"     当前采样率 / Rate " +
            formatRate(info.divider) + L" kS/s     回读 / Read " + clock);
        set(identity, L"ID " + formatHex(info.id, L' ') + L"     硬件 / HW " +
            formatHex(info.hardware, L' ') + L"     固件 / FW " + formatHex(info.firmware, L' ') +
            L"     启动计数 / Boot count " + std::to_wstring(info.boot));
        if (initializeEditors_) {
            set(newIp, formatIp(net.endpoint.ip));
            set(newPort, std::to_wstring(net.endpoint.port));
            set(gateway, formatIp(net.gateway));
            set(mask, formatIp(net.mask));
            set(rate, info.divider ? formatRate(info.divider) : L"");
            choose(range, info.range == 1 || info.range == 2 ? info.range - 1 : -1);
            initializeEditors_ = false;
        }
        if (!checked(control(unlock))) set(mac, formatHex(net.mac));
    }
    void renderHit(const Hit& result) {
        const int index = static_cast<int>(hits_.size());
        hits_.push_back(result);
        auto endpoint = formatEndpoint(result.target.endpoint);
        LVITEMW item{};
        item.mask = LVIF_TEXT;
        item.iItem = index;
        item.pszText = endpoint.data();
        ListView_InsertItem(control(results), &item);
        auto address = formatHex(result.info.network.mac);
        auto name = result.target.adapter.name;
        auto identityText = result.info.verifiedHardware() ? std::wstring(L"E1682") :
                            L"待确认 / Unverified · " + formatHex(result.info.hardware, L' ');
        ListView_SetItemText(control(results), index, 1, address.data());
        ListView_SetItemText(control(results), index, 2, name.data());
        ListView_SetItemText(control(results), index, 3, identityText.data());
    }
    void recoveryValue(const Event& event) {
        pending_ = event.pending;
        if (!pending_ || !event.previous) {
            set(recovery, L"");
            return;
        }
        const auto serialize = [](const Network& net) {
            return formatEndpoint(net.endpoint) + L" GW " + formatIp(net.gateway) +
                L" / " + formatIp(net.mask) + L" / " + formatHex(net.mac);
        };
        set(recovery, L"旧 / Old " + serialize(*event.previous) + L" → 新 / New " + serialize(*pending_));
    }
    void events() {
        for (const auto& event : session_->drain()) {
            switch (event.kind) {
            case EventKind::state:
                phase_ = event.phase;
                set(status, event.text);
                if (phase_ == Phase::offline) {
                    current_.reset();
                    set(currentNetwork, L"");
                    set(currentAdc, L"");
                    set(identity, L"");
                    lockMac();
                }
                if (phase_ == Phase::restartPending && askRestart_) {
                    askRestart_ = false;
                    if (MessageBoxW(hwnd_, L"现在重启设备？选择“否”可稍后重启。\n"
                                    L"Restart now? Choose No to restart later.",
                                    L"需要重启 / Restart required",
                                    MB_YESNO | MB_ICONQUESTION | MB_DEFBUTTON2) == IDYES)
                        restartDevice(false);
                }
                if (phase_ == Phase::offline || phase_ == Phase::ready) askRestart_ = false;
                break;
            case EventKind::snapshot:
                current_ = event.info;
                renderInfo(*current_);
                break;
            case EventKind::hit: renderHit(*event.hit); break;
            case EventKind::networkPending: recoveryValue(event); break;
            case EventKind::message: set(status, event.text); break;
            }
        }
        enable();
    }
    void submit(Job job, Phase next = Phase::busy) {
        phase_ = next;
        enable();
        session_->submit(std::move(job));
    }
    void findDevices() {
        const int a = selection(adapter);
        const auto p = portNumber(read(control(searchPort)));
        if (a < 0 || !p) {
            showError(L"请选择网卡并输入有效端口 / Select an adapter and a valid port");
            return;
        }
        const auto& selected = options_[a];
        const auto prefix = std::clamp(selected.prefix, 24u, 30u);
        std::optional<Subnet> network;
        switch (selection(scope)) {
        case 0: network = Subnet{selected.binding.source & prefixMask(prefix), prefix}; break;
        case 1: network = Subnet{0xc0a80100u, 24}; break;
        default: network = parseSubnet(read(control(subnet))); break;
        }
        if (!network || !validDeviceIp(network->first())) {
            showError(L"请输入 /24–/30 的有效 IPv4 网段 / Enter a valid IPv4 subnet (/24–/30)");
            return;
        }
        hits_.clear();
        ListView_DeleteAllItems(control(results));
        submit(Job{Action::scan, {{network->first(), *p}, selected, *network}});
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
        if (hit >= 0 && hits_[hit].target.endpoint == target.endpoint) {
            target = hits_[hit].target;
        } else if (elevated_) {
            const int a = selection(adapter);
            if (a >= 0) {
                target.adapter = options_[a];
                target.subnet = {*ip & prefixMask(24), 24};
                if (selection(scope) == 2) {
                    const auto chosen = parseSubnet(read(control(subnet)));
                    if (chosen && chosen->contains(*ip)) target.subnet = *chosen;
                }
            }
        }
        initializeEditors_ = true;
        verifiedOverride_ = checked(control(trust));
        lockMac();
        Job job{Action::connect, target};
        job.allowUnverified = verifiedOverride_;
        submit(job);
    }
    void openElevated() {
        wchar_t file[32768]{};
        const DWORD length = GetModuleFileNameW(nullptr, file, 32768);
        if (!length || length == 32768) {
            showError(L"无法定位程序 / Cannot locate executable");
            return;
        }
        if (reinterpret_cast<INT_PTR>(ShellExecuteW(hwnd_, L"runas", file,
                L"--cross-subnet", nullptr, SW_SHOWNORMAL)) <= 32)
            showError(L"未启动跨网段窗口 / Cross-subnet window did not start");
    }
    void applyNetwork() {
        const auto ip = parseIp(read(control(newIp)));
        const auto p = portNumber(read(control(newPort)));
        const auto gw = parseIp(read(control(gateway)));
        const auto mk = parseIp(read(control(mask)));
        const bool unlocked = checked(control(unlock));
        const auto addr = unlocked ? parseMac(read(control(mac))) : std::optional{current_->network.mac};
        if (!ip || !p || !gw || !mk || !addr || !validNetwork({{*ip, *p}, *gw, *mk, *addr})) {
            showError(L"请检查 IP、端口、网关、掩码和 MAC / Check the IP, port, gateway, mask and MAC");
            return;
        }
        if (unlocked && *addr != current_->network.mac &&
            MessageBoxW(hwnd_, (L"确认将活动 MAC 改为 " + formatHex(*addr) +
                              L"？\nChange the active MAC address?").c_str(),
                        L"确认 MAC / Confirm MAC", MB_YESNO | MB_ICONWARNING | MB_DEFBUTTON2) != IDYES)
            return;
        if (MessageBoxW(hwnd_, (L"写入后需重启。新地址 / Restart required. New endpoint: " +
                        formatEndpoint({*ip, *p})).c_str(), L"应用网络设置 / Apply network settings",
                        MB_YESNO | MB_ICONQUESTION | MB_DEFBUTTON2) != IDYES) return;
        Job job{Action::network};
        job.network = {{*ip, *p}, *gw, *mk, *addr};
        job.macUnlocked = unlocked;
        askRestart_ = true;
        submit(job);
    }
    void restartDevice(bool confirm) {
        if (confirm && MessageBoxW(hwnd_, L"确认重启设备？\nRestart the device?",
            L"重启 / Restart", MB_YESNO | MB_ICONQUESTION | MB_DEFBUTTON2) != IDYES) return;
        initializeEditors_ = true;
        lockMac();
        submit(Job{Action::restart}, Phase::restarting);
    }
    void action(int id, int notification) {
        if (id == scope && notification == CBN_SELCHANGE) {
            enable();
            return;
        }
        if (id == rate && notification == EN_CHANGE) {
            const auto div = parseRate(read(control(rate)));
            set(rateActual, div ? L"实际设置 / Effective   " + formatRate(*div) +
                L" kS/s   ·   DIV " + std::to_wstring(*div) : L"");
            return;
        }
        if (notification != BN_CLICKED) return;
        switch (id) {
        case search: findDevices(); break;
        case cross: openElevated(); break;
        case connect: connectDevice(); break;
        case cancel: session_->cancel(); break;
        case unlock:
            if (!checked(control(unlock)) && current_) set(mac, formatHex(current_->network.mac));
            enable();
            break;
        case networkApply: if (current_ && phase_ == Phase::ready) applyNetwork(); break;
        case restart: restartDevice(true); break;
        case rangeApply: {
            const int item = selection(range);
            if (item < 0) showError(L"请选择量程 / Select a range");
            else submit(Job{Action::range, {}, static_cast<std::uint16_t>(item + 1)});
            break;
        }
        case rateApply: {
            const auto value = parseRate(read(control(rate)));
            if (!value) showError(L"请输入有效采样率（约 1.984–200 kS/s） / Enter a valid sample rate");
            else submit(Job{Action::rate, {}, *value});
            break;
        }
        }
    }
    LRESULT dispatch(UINT message, WPARAM wparam, LPARAM lparam) {
        switch (message) {
        case WM_CREATE: create(); return 0;
        case WM_COMMAND: action(LOWORD(wparam), HIWORD(wparam)); return 0;
        case WM_SIZE: arrange(); return 0;
        case WM_GETMINMAXINFO: {
            auto* info = reinterpret_cast<MINMAXINFO*>(lparam);
            RECT rect{0, 0, scale(909), scale(595)};
            AdjustWindowRectExForDpi(&rect, WS_OVERLAPPEDWINDOW, FALSE, 0, dpi_);
            info->ptMinTrackSize = {rect.right - rect.left, rect.bottom - rect.top};
            return 0;
        }
        case WM_DPICHANGED: {
            const auto& bounds = *reinterpret_cast<RECT*>(lparam);
            fontAndLayout(HIWORD(wparam));
            SetWindowPos(hwnd_, nullptr, bounds.left, bounds.top, bounds.right - bounds.left,
                         bounds.bottom - bounds.top, SWP_NOZORDER | SWP_NOACTIVATE);
            return 0;
        }
        case WM_NOTIFY: {
            const auto* note = reinterpret_cast<NMHDR*>(lparam);
            if (note->idFrom == results && (note->code == LVN_ITEMCHANGED || note->code == NM_DBLCLK)) {
                const int index = ListView_GetNextItem(control(results), -1, LVNI_SELECTED);
                if (index >= 0 && static_cast<std::size_t>(index) < hits_.size() && phase_ == Phase::offline) {
                    set(host, formatIp(hits_[index].target.endpoint.ip));
                    set(port, std::to_wstring(hits_[index].target.endpoint.port));
                    if (note->code == NM_DBLCLK) connectDevice();
                }
            }
            return 0;
        }
        case changed: events(); return 0;
        case WM_CLOSE: {
            if (pending_ && MessageBoxW(hwnd_, L"有待验证的网络设置，关闭前可复制新旧地址。\n"
                L"Network settings are pending. Copy both endpoints before closing.",
                L"关闭 / Close", MB_OKCANCEL | MB_ICONWARNING | MB_DEFBUTTON2) != IDOK)
                return 0;
            DestroyWindow(hwnd_);
            return 0;
        }
        case WM_DESTROY: session_.reset(); PostQuitMessage(0); return 0;
        default: return DefWindowProcW(hwnd_, message, wparam, lparam);
        }
    }
    HWND hwnd_{};
    HFONT font_{};
    UINT dpi_{96};
    bool elevated_{}, initializeEditors_{}, askRestart_{}, verifiedOverride_{};
    Phase phase_{Phase::offline};
    std::vector<Placement> layout_;
    std::vector<Adapter> options_;
    std::vector<Hit> hits_;
    std::optional<Info> current_;
    std::optional<Network> pending_;
    std::unique_ptr<Session> session_;
};
}

int WINAPI wWinMain(HINSTANCE instance, HINSTANCE, PWSTR args, int show) {
    try {
        Winsock library;
        const bool elevated = std::wstring_view(args) == L"--cross-subnet";
        if (elevated && !isElevated()) throw Failure{L"请通过跨网段按钮启动管理员窗口 / Open Cross-subnet as administrator"};
        INITCOMMONCONTROLSEX controls{sizeof(controls), ICC_LISTVIEW_CLASSES | ICC_STANDARD_CLASSES};
        InitCommonControlsEx(&controls);
        WNDCLASSEXW type{};
        type.cbSize = sizeof(type);
        type.lpfnWndProc = Window::procedure;
        type.hInstance = instance;
        type.hCursor = LoadCursorW(nullptr, IDC_ARROW);
        type.hIcon = LoadIconW(nullptr, IDI_APPLICATION);
        type.hbrBackground = reinterpret_cast<HBRUSH>(COLOR_BTNFACE + 1);
        type.lpszClassName = windowClass;
        if (!RegisterClassExW(&type)) return 1;
        Window window(elevated);
        const auto dpi = GetDpiForSystem();
        RECT rect{0, 0, MulDiv(909, dpi, 96), MulDiv(595, dpi, 96)};
        AdjustWindowRectExForDpi(&rect, WS_OVERLAPPEDWINDOW, FALSE, 0, dpi);
        HWND hwnd = CreateWindowExW(0, windowClass,
            elevated ? L"E1682 配置 / Configuration — 跨网段 / Cross-subnet" : L"E1682 配置 / Configuration",
            WS_OVERLAPPEDWINDOW, CW_USEDEFAULT, CW_USEDEFAULT, rect.right - rect.left,
            rect.bottom - rect.top, nullptr, nullptr, instance, &window);
        if (!hwnd) return 1;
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
    } catch (const Failure& error) {
        MessageBoxW(nullptr, error.message.c_str(), L"E1682 配置 / Configuration", MB_ICONERROR);
        return 1;
    }
}
