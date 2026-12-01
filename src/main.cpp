#include "session.hpp"

#include <commctrl.h>
#include <shellapi.h>
#include <algorithm>
#include <cwchar>
#include <memory>
#include <set>

namespace {
using namespace e1682;
constexpr UINT changed = WM_APP + 1;
constexpr wchar_t windowClass[] = L"E1682ConfigWindow";
enum Control {
    adapter = 100, scope, subnet, searchPort, search, cross, results,
    host, port, connect, cancel, status = 112, currentAdc = 114, identity,
    newIp, newPort, gateway, mask, mac, unlock, networkApply, range = 125, rangeApply, rate, rateApply, rateActual, progressBar, progressText, scanNote, chinese = 500, english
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
    struct Placement { HWND handle; int x, y, w, h; bool stretch; std::wstring caption; };
    HWND control(int id) const { return GetDlgItem(hwnd_, id); }
    void set(int id, const std::wstring& value) { SetWindowTextW(control(id), value.c_str()); }
    void showError(const wchar_t* message) { statusText_ = message; renderStatus(); }

    void add(int id, const wchar_t* kind, const wchar_t* text, DWORD styles,
             int x, int y, int width, int height, bool stretch = false, DWORD extended = 0) {
        HWND item = CreateWindowExW(extended, kind, text, WS_CHILD | WS_VISIBLE | styles,
                                    0, 0, 0, 0, hwnd_,
                                    reinterpret_cast<HMENU>(static_cast<INT_PTR>(id)),
                                    GetModuleHandleW(nullptr), nullptr);
        layout_.push_back({item, x, y, width, height, stretch, std::wstring_view(kind) == L"EDIT" ? L"" : text});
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
        SendMessageW(control(progressBar), PBM_SETRANGE32, 0, p.total ? p.total : 508);
        SendMessageW(control(progressBar), PBM_SETPOS, p.checked, 0);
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
        set(scanNote, notes);
    }
    void renderStatus() {
        auto text = tr(statusText_);
        if (phase_ == Phase::offline && pending_ && previous_)
            text += L"   " + tr(L"旧地址 / Previous") + L" " + formatEndpoint(previous_->endpoint) +
                    L" → " + formatEndpoint(pending_->endpoint);
        set(status, text);
    }
    void language() {
        CheckMenuRadioItem(languageMenu_, chinese, english, english_ ? english : chinese, MF_BYCOMMAND);
        SetWindowTextW(hwnd_, tr(elevated_ ? L"E1682 配置（跨网段） / E1682 Configuration (Cross-subnet)" :
                                  L"E1682 配置 / E1682 Configuration").c_str());
        for (auto& item : layout_)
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
        renderStatus();
        renderProgress();
        if (current_) renderInfo(*current_);
        updateEffective();
        enable();
        DrawMenuBar(hwnd_);
    }
    void create() {
        english_ = preference(L"Language") == L"en";
        HMENU bar = CreateMenu();
        languageMenu_ = CreatePopupMenu();
        AppendMenuW(languageMenu_, MF_STRING, chinese, L"简体中文");
        AppendMenuW(languageMenu_, MF_STRING, english, L"English");
        AppendMenuW(bar, MF_POPUP, reinterpret_cast<UINT_PTR>(languageMenu_), L"语言 / Language");
        SetMenu(hwnd_, bar);

        add(0, L"BUTTON", L"设备搜索 / Device discovery", BS_GROUPBOX, 10, 6, 889, 254, true);
        label(L"选择网卡 / Network adapter", 23, 30, 218);
        combo(adapter, 23, 53, 208);
        label(L"搜索范围 / Search range", 240, 30, 235);
        combo(scope, 240, 53, 244);
        edit(subnet, L"192.168.1.0/24", 492, 53, 131);
        label(L"端口 / Port", 630, 30, 66);
        edit(searchPort, L"6000", 630, 53, 60);
        button(search, L"搜索 / Search", 700, 52, 86);
        button(cross, L"跨网段 / Cross-subnet", 792, 52, 95);
        add(results, WC_LISTVIEWW, L"", WS_TABSTOP | LVS_REPORT | LVS_SINGLESEL | LVS_SHOWSELALWAYS,
            23, 89, 864, 105, true, WS_EX_CLIENTEDGE);
        ListView_SetExtendedListViewStyle(control(results), LVS_EX_FULLROWSELECT | LVS_EX_DOUBLEBUFFER);
        for (int i = 0; i < 4; ++i) {
            LVCOLUMNW c{};
            c.mask = LVCF_TEXT;
            c.pszText = const_cast<wchar_t*>(L"");
            ListView_InsertColumn(control(results), i, &c);
        }
        add(progressBar, PROGRESS_CLASSW, L"", PBS_SMOOTH, 23, 205, 358, 16);
        add(progressText, L"STATIC", L"", SS_NOPREFIX, 392, 203, 495, 23, true);
        add(scanNote, L"STATIC", L"", SS_NOPREFIX, 23, 229, 864, 23, true);

        add(0, L"BUTTON", L"设备连接与配置 / Connection and settings", BS_GROUPBOX, 10, 269, 889, 310, true);
        label(L"设备 IP / Device IP", 23, 293, 145);
        edit(host, L"192.168.1.250", 23, 315, 142);
        label(L"端口 / Port", 176, 293, 80);
        edit(port, L"6000", 176, 315, 75);
        button(connect, L"连接 / Connect", 262, 314, 90);
        button(cancel, L"断开 / Disconnect", 361, 314, 98);
        add(currentAdc, L"STATIC", L"", SS_NOPREFIX, 479, 317, 394, 22, true);
        add(status, L"STATIC", L"", SS_NOPREFIX, 23, 350, 860, 35, true);
        add(identity, L"STATIC", L"", SS_NOPREFIX, 23, 388, 860, 22, true);

        const wchar_t* names[] = {L"IP 地址 / IP address", L"端口 / Port", L"网关 / Gateway",
                                  L"子网掩码 / Subnet mask", L"MAC"};
        const int fields[] = {newIp, newPort, gateway, mask, mac};
        const int left[] = {23, 162, 235, 377, 518};
        const int width[] = {131, 65, 134, 133, 154};
        for (int i = 0; i < 5; ++i) {
            label(names[i], left[i], 424, width[i]);
            edit(fields[i], L"", left[i], 448, width[i], fields[i] == mac);
        }
        add(unlock, L"BUTTON", L"解锁 MAC / Unlock MAC", WS_TABSTOP | BS_AUTOCHECKBOX,
            679, 447, 103, 27);
        button(networkApply, L"应用 / Apply", 785, 447, 103);
        label(L"输入量程 / Input range", 23, 498, 150);
        combo(range, 23, 523, 108);
        option(range, L"±5 V");
        option(range, L"±10 V");
        button(rangeApply, L"应用 / Apply", 140, 522, 77);
        label(L"采样率 / Sample rate (kS/s)", 248, 498, 210);
        edit(rate, L"", 248, 523, 112);
        button(rateApply, L"应用 / Apply", 370, 522, 77);
        add(rateActual, L"STATIC", L"", SS_NOPREFIX, 460, 525, 424, 23, true);
        options_ = adapters();
        const auto last = preference(L"Adapter");
        int selected = 0;
        for (int i = 0; i < static_cast<int>(options_.size()); ++i) {
            const auto& a = options_[i];
            option(adapter, (a.name + L" · " + formatIp(a.binding.source)).c_str());
            if (a.key == last && a.physical) selected = i;
        }
        if (!options_.empty()) choose(adapter, selected);
        language();
        fontAndLayout(GetDpiForWindow(hwnd_));
        session_ = std::make_unique<Session>(elevated_, [this] { PostMessageW(hwnd_, changed, 0, 0); });
        enable();
    }
    void fontAndLayout(UINT dpi) {
        dpi_ = dpi ? dpi : 96;
        HFONT old = font_;
        NONCLIENTMETRICSW m{};
        m.cbSize = sizeof(m);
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
        const bool ready = phase_ == Phase::ready && current_.has_value();
        for (int id : {adapter, scope, searchPort, subnet}) EnableWindow(control(id), !scanning_);
        ShowWindow(control(subnet), selection(scope) == 2 ? SW_SHOW : SW_HIDE);
        EnableWindow(control(search), !options_.empty() && !stopping_);
        set(search, tr(scanning_ ? L"停止搜索 / Stop search" : L"搜索 / Search"));
        ShowWindow(control(cross), elevated_ ? SW_HIDE : SW_SHOW);
        for (int id : {host, port, connect}) EnableWindow(control(id), offline);
        EnableWindow(control(cancel), !offline);
        for (int id : {newIp, newPort, gateway, mask, mac, unlock, range, rate, rangeApply, rateApply})
            EnableWindow(control(id), ready);
        const bool staged = phase_ == Phase::restartPending;
        EnableWindow(control(networkApply), staged || (ready && (dirty_.contains(newIp) ||
            dirty_.contains(newPort) || dirty_.contains(mask) || dirty_.contains(gateway) || dirty_.contains(mac))));
        set(networkApply, tr(staged ? L"重启生效 / Restart to apply" : L"应用 / Apply"));
        SendMessageW(control(mac), EM_SETREADONLY, !checked(control(unlock)), 0);
    }
    void lockMac() {
        SendMessageW(control(unlock), BM_SETCHECK, BST_UNCHECKED, 0);
        SendMessageW(control(mac), EM_SETREADONLY, TRUE, 0);
    }
    void updateEffective() {
        const auto divider = parseRate(read(control(rate)));
        set(rateActual, divider ? tr(L"实际采样率 / Effective rate") + L"  " +
            formatRate(*divider) + L" kS/s  ·  DIV " + std::to_wstring(*divider) : L"");
    }
    void renderInfo(const Info& info) {
        const auto& net = pending_ ? *pending_ : info.network;
        set(currentAdc, tr(L"最后回读 / Last read") + L"  " + readTime_);
        set(identity, L"ID " + formatHex(info.id, L' ') + L"     " + tr(L"硬件 / Hardware") + L" " +
            formatHex(info.hardware, L' ') + L"     " + tr(L"固件 / Firmware") + L" " +
            formatHex(info.firmware, L' ') + L"     " + tr(L"启动计数 / Boot count") + L" " + std::to_wstring(info.boot));
        filling_ = true;
        auto fill = [&](int id, const std::wstring& value) {
            if (!dirty_.contains(id) && read(control(id)) != value) set(id, value);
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
        auto identityText = formatHex(result.info.id);
        ListView_SetItemText(control(results), index, 1, address.data());
        ListView_SetItemText(control(results), index, 2, name.data());
        ListView_SetItemText(control(results), index, 3, identityText.data());
    }
    void events() {
        for (const auto& event : session_->drain()) {
            switch (event.kind) {
            case EventKind::state:
                phase_ = event.phase;
                statusText_ = event.text;
                renderStatus();
                if (phase_ == Phase::offline) {
                    current_.reset();
                    set(currentAdc, L"");
                    set(identity, L"");
                    lockMac();
                }
                break;
            case EventKind::snapshot: {
                SYSTEMTIME now{};
                GetLocalTime(&now);
                wchar_t clock[12]{};
                std::swprintf(clock, 12, L"%02u:%02u:%02u", now.wHour, now.wMinute, now.wSecond);
                readTime_ = clock;
                current_ = event.info;
                renderInfo(*current_);
                break;
            }
            case EventKind::hit: renderHit(*event.hit); break;
            case EventKind::networkPending:
                if (!event.pending && pending_ && previous_) {
                    for (std::size_t i = 0; i < hits_.size(); ++i) {
                        auto& hit = hits_[i];
                        if (hit.target.endpoint != previous_->endpoint || hit.info.network.mac != previous_->mac) continue;
                        hit.target.endpoint = pending_->endpoint;
                        hit.target.subnet = {pending_->endpoint.ip & prefixMask(24), 24};
                        hit.info.network = *pending_;
                        auto endpoint = formatEndpoint(hit.target.endpoint);
                        auto address = formatHex(hit.info.network.mac);
                        ListView_SetItemText(control(results), static_cast<int>(i), 0, endpoint.data());
                        ListView_SetItemText(control(results), static_cast<int>(i), 1, address.data());
                    }
                    set(host, formatIp(pending_->endpoint.ip));
                    set(port, std::to_wstring(pending_->endpoint.port));
                }
                pending_ = event.pending;
                previous_ = event.previous;
                for (int id : {newIp, newPort, gateway, mask, mac}) dirty_.erase(id);
                lockMac();
                if (current_) renderInfo(*current_);
                break;
            case EventKind::progress:
                progress_ = event.progress;
                scanning_ = !progress_.finished;
                if (!scanning_) stopping_ = false;
                renderProgress();
                break;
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
        hits_.clear();
        ListView_DeleteAllItems(control(results));
        progress_ = {};
        scanning_ = true;
        enable();
        session_->startScan(selected, *p, std::move(ranges));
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
        dirty_.clear();
        set(host, formatIp(*ip));
        set(port, std::to_wstring(*p));
        lockMac();
        Job job{Action::connect, target};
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
            MessageBoxW(hwnd_, (tr(L"确认修改活动 MAC？ / Change active MAC?") + L" " + formatHex(*addr)).c_str(),
                        L"MAC", MB_YESNO | MB_ICONWARNING | MB_DEFBUTTON2) != IDYES) return;
        Job job{Action::network};
        job.network = {{*ip, *p}, *gw, *mk, *addr};
        job.macUnlocked = unlocked;
        submit(job);
    }
    void restartDevice() {
        if (!pending_) return;
        set(host, formatIp(pending_->endpoint.ip));
        set(port, std::to_wstring(pending_->endpoint.port));
        lockMac();
        submit(Job{Action::restart}, Phase::restarting);
    }
    void action(int id, int notification) {
        if (id == chinese || id == english) {
            english_ = id == english;
            savePreference(L"Language", english_ ? L"en" : L"zh");
            language();
            return;
        }
        if (id == adapter && notification == CBN_SELCHANGE && selection(adapter) >= 0)
            savePreference(L"Adapter", options_[selection(adapter)].key);
        if (id == scope && notification == CBN_SELCHANGE) { enable(); return; }
        const bool edited = ((id >= newIp && id <= mac) || id == rate) && notification == EN_CHANGE;
        if (edited || (id == range && notification == CBN_SELCHANGE)) {
            if (id == rate) updateEffective();
            if (!filling_ && current_ && phase_ == Phase::ready) {
                dirty_.insert(id);
                enable();
            }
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
        case WM_SIZE: arrange(); return 0;
        case WM_GETMINMAXINFO: {
            auto* info = reinterpret_cast<MINMAXINFO*>(lparam);
            RECT rect{0, 0, scale(909), scale(595)};
            AdjustWindowRectExForDpi(&rect, WS_OVERLAPPEDWINDOW, TRUE, 0, dpi_);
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
            if (pending_ && MessageBoxW(hwnd_, tr(L"有待验证的网络设置，仍要关闭？ / Close with pending network settings?").c_str(),
                tr(L"关闭 / Close").c_str(), MB_OKCANCEL | MB_ICONWARNING | MB_DEFBUTTON2) != IDOK) return 0;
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
    bool elevated_{}, english_{}, scanning_{}, stopping_{}, filling_{};
    HMENU languageMenu_{};
    std::set<int> dirty_;
    ScanProgress progress_;
    std::wstring readTime_, statusText_{L"未连接 / Disconnected"};
    Phase phase_{Phase::offline};
    std::vector<Placement> layout_;
    std::vector<Adapter> options_;
    std::vector<Hit> hits_;
    std::optional<Info> current_;
    std::optional<Network> pending_, previous_;
    std::unique_ptr<Session> session_;
};
}

int WINAPI wWinMain(HINSTANCE instance, HINSTANCE, PWSTR args, int show) {
    try {
        Winsock library;
        const bool elevated = std::wstring_view(args) == L"--cross-subnet";
        if (elevated && !isElevated()) throw Failure{L"请通过跨网段按钮启动管理员窗口 / Open Cross-subnet as administrator"};
        INITCOMMONCONTROLSEX controls{sizeof(controls), ICC_LISTVIEW_CLASSES | ICC_STANDARD_CLASSES | ICC_PROGRESS_CLASS};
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
        AdjustWindowRectExForDpi(&rect, WS_OVERLAPPEDWINDOW, TRUE, 0, dpi);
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
