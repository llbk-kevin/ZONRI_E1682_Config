#include "window.hpp"
#include "appearance.hpp"

#include <commctrl.h>
#include <uxtheme.h>
#include <algorithm>
#include <cwchar>
#include <memory>
#include <set>

namespace {
using namespace e1682;
constexpr UINT changed = WM_APP + 1;
constexpr wchar_t windowClass[] = L"E1682ConfigWindow";
enum Control {
    adapter = 100, scope, subnet, searchPort, search, results = 106,
    host, port, connect, cancel, status = 112, lastRead = 114, identity,
    newIp, newPort, gateway, mask, mac, networkApply = 122, range = 125, rangeApply, rate, rateApply,
    progressBar = 130, progressText, scanNote, restart, restore, progressStill = 136,
    searchTitle = 200, configTitle, adapterLabel, scopeLabel, cidrLabel, searchPortLabel,
    hostLabel, portLabel, firstNetworkLabel, rangeLabel = firstNetworkLabel + 5, rateLabel,
    chinese = 500, english, searchSettings, about
};
constexpr UINT fitColumns = WM_APP + 2;
constexpr int baseWidth = 880, baseHeight = 552;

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
class Window {
public:
    Window(bool elevated, AddressService* service, AboutActions& update) : elevated_(elevated), service_(service), update_(update) {}
    ~Window() { DeleteObject(font_); DeleteObject(headingFont_); }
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
    struct Item { HWND handle; std::wstring caption; };
    HWND control(int id) const { return GetDlgItem(hwnd_, id); }
    void set(int id, const std::wstring& value) {
        if (read(control(id)) != value) SetWindowTextW(control(id), value.c_str());
    }
    void showError(const wchar_t* message) { statusText_ = message; renderStatus(); }

    void add(int id, const wchar_t* kind, const wchar_t* text, DWORD styles, DWORD extended = 0) {
        HWND item = CreateWindowExW(extended, kind, text, WS_CHILD | WS_VISIBLE | styles,
                                    0, 0, 0, 0, hwnd_, reinterpret_cast<HMENU>(static_cast<INT_PTR>(id)),
                                    GetModuleHandleW(nullptr), nullptr);
        items_.push_back({item, std::wstring_view(kind) == L"EDIT" ? L"" : text});
    }
    void label(int id, const wchar_t* text = L"") { add(id, L"STATIC", text, SS_NOPREFIX); }
    void edit(int id, const wchar_t* text = L"") {
        add(id, L"EDIT", text, WS_TABSTOP | ES_AUTOHSCROLL, WS_EX_CLIENTEDGE);
        SendMessageW(control(id), EM_SETLIMITTEXT, 64, 0);
    }
    void button(int id, const wchar_t* text) { add(id, L"BUTTON", text, WS_TABSTOP | BS_PUSHBUTTON); }
    void combo(int id) { add(id, L"COMBOBOX", L"", WS_TABSTOP | CBS_DROPDOWNLIST | WS_VSCROLL); }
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
        int active = scanning_ ? progressBar : progressStill;
        ShowWindow(control(scanning_ ? progressStill : progressBar), SW_HIDE);
        ShowWindow(control(active), SW_SHOWNOACTIVATE);
        if (SendMessageW(control(active), PBM_GETRANGE, FALSE, 0) != (p.total ? p.total : 508))
            SendMessageW(control(active), PBM_SETRANGE32, 0, p.total ? p.total : 508);
        SendMessageW(control(active), PBM_SETPOS, p.checked, 0);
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
        const bool wasEmpty = read(control(scanNote)).empty();
        set(scanNote, notes);
        if (wasEmpty != notes.empty()) arrange();
    }
    void renderStatus() {
        auto text = tr(statusText_);
        if (phase_ == Phase::offline && pending_ && previous_)
            text += L"   " + tr(L"旧地址 / Previous") + L" " + formatEndpoint(previous_->endpoint) +
                    L" → " + formatEndpoint(pending_->endpoint);
        if (read(control(status)) != text) {
            set(status, text);
            arrange();
        }
    }
    void language() {
        CheckMenuRadioItem(languageMenu_, chinese, english, english_ ? english : chinese, MF_BYCOMMAND);
        SetWindowTextW(hwnd_, tr(L"E1682 配置工具 / E1682 Configuration").c_str());
        HMENU bar = GetMenu(hwnd_);
        ModifyMenuW(bar, 0, MF_BYPOSITION | MF_POPUP, reinterpret_cast<UINT_PTR>(settingsMenu_), tr(L"设置 / Settings").c_str());
        ModifyMenuW(bar, 2, MF_BYPOSITION | MF_POPUP, reinterpret_cast<UINT_PTR>(helpMenu_), tr(L"帮助 / Help").c_str());
        ModifyMenuW(settingsMenu_, searchSettings, MF_BYCOMMAND, searchSettings, tr(L"搜索参数… / Search settings…").c_str());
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
        HMENU bar = CreateMenu();
        settingsMenu_ = CreatePopupMenu();
        languageMenu_ = CreatePopupMenu();
        helpMenu_ = CreatePopupMenu();
        AppendMenuW(settingsMenu_, MF_STRING, searchSettings, L"搜索参数…");
        AppendMenuW(languageMenu_, MF_STRING, chinese, L"简体中文");
        AppendMenuW(languageMenu_, MF_STRING, english, L"English");
        AppendMenuW(helpMenu_, MF_STRING, about, L"关于…");
        AppendMenuW(bar, MF_POPUP, reinterpret_cast<UINT_PTR>(settingsMenu_), L"设置");
        AppendMenuW(bar, MF_POPUP, reinterpret_cast<UINT_PTR>(languageMenu_), L"语言 / Language");
        AppendMenuW(bar, MF_POPUP, reinterpret_cast<UINT_PTR>(helpMenu_), L"帮助");
        SetMenu(hwnd_, bar);
        menuColors();

        label(searchTitle, L"设备搜索 / Device discovery");
        label(adapterLabel, L"选择网卡 / Network adapter");
        combo(adapter);
        label(scopeLabel, L"搜索范围 / Search range");
        combo(scope);
        label(cidrLabel, L"自定义网段 / IPv4 subnet");
        edit(subnet, L"192.168.1.0/24");
        label(searchPortLabel, L"搜索端口 / Search port");
        edit(searchPort, L"6000");
        button(search, L"搜索 / Search");
        add(progressBar, PROGRESS_CLASSW, L"", PBS_SMOOTH);
        add(progressStill, PROGRESS_CLASSW, L"", PBS_SMOOTH);
        SetWindowTheme(control(progressStill), L"", L"");
        SendMessageW(control(progressStill), PBM_SETBARCOLOR, 0, GetSysColor(COLOR_GRAYTEXT));
        label(progressText);
        add(results, WC_LISTVIEWW, L"", WS_TABSTOP | LVS_REPORT | LVS_SINGLESEL | LVS_SHOWSELALWAYS, WS_EX_CLIENTEDGE);
        ListView_SetExtendedListViewStyle(control(results), LVS_EX_FULLROWSELECT | LVS_EX_DOUBLEBUFFER);
        for (int i = 0; i < 4; ++i) {
            LVCOLUMNW c{};
            c.mask = LVCF_TEXT;
            c.pszText = const_cast<wchar_t*>(L"");
            ListView_InsertColumn(control(results), i, &c);
        }
        label(scanNote);
        label(configTitle, L"设备连接与配置 / Connection and settings");
        label(hostLabel, L"设备 IP / Device IP");
        edit(host, L"192.168.1.250");
        label(portLabel, L"端口 / Port");
        edit(port, L"6000");
        button(connect, L"连接 / Connect");
        button(cancel, L"断开 / Disconnect");
        label(status);
        label(lastRead);
        button(restart, L"软重启 / Soft restart");
        button(restore, L"恢复默认设置… / Restore defaults…");
        label(identity);
        const wchar_t* names[]{L"IP 地址 / IP address", L"端口 / Port", L"网关 / Gateway",
                              L"子网掩码 / Subnet mask", L"MAC 地址 / MAC address"};
        for (int i = 0; i < 5; ++i) {
            label(firstNetworkLabel + i, names[i]);
            edit(newIp + i);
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
        options_ = adapters();
        const auto last = preference(L"Adapter");
        int selected = 0;
        for (int i = 0; i < static_cast<int>(options_.size()); ++i) {
            const auto& a = options_[i];
            option(adapter, (a.name + L" · " + formatIp(a.binding.source)).c_str());
            if (a.key == last && a.physical) selected = i;
        }
        if (!options_.empty()) choose(adapter, selected);
        fontAndLayout(GetDpiForWindow(hwnd_));
        language();
        session_ = std::make_unique<Session>(elevated_, [this] { PostMessageW(hwnd_, changed, 0, 0); }, service_);
        enable();
    }
    void fontAndLayout(UINT dpi) {
        dpi_ = dpi ? dpi : 96;
        NONCLIENTMETRICSW metrics{};
        metrics.cbSize = sizeof(metrics);
        SystemParametersInfoForDpi(SPI_GETNONCLIENTMETRICS, sizeof(metrics), &metrics, 0, dpi_);
        auto oldFont = font_, oldHeading = headingFont_;
        font_ = CreateFontIndirectW(&metrics.lfMessageFont);
        metrics.lfMessageFont.lfWeight = FW_SEMIBOLD;
        headingFont_ = CreateFontIndirectW(&metrics.lfMessageFont);
        for (auto& item : items_) {
            const auto id = GetDlgCtrlID(item.handle);
            const auto font = id == searchTitle || id == configTitle ? headingFont_ : font_;
            SendMessageW(item.handle, WM_SETFONT, reinterpret_cast<WPARAM>(font), FALSE);
        }
        DeleteObject(oldFont);
        DeleteObject(oldHeading);
        setWindowIcons(hwnd_, dpi_);
        arrange();
    }
    int scale(int value) const { return MulDiv(value, dpi_, 96); }
    int logical(int pixels) const { return MulDiv(pixels, 96, dpi_); }
    void arrange() {
        if (!font_ || !control(rateApply) || IsIconic(hwnd_)) return;
        RECT client{};
        GetClientRect(hwnd_, &client);
        if (!client.right || !client.bottom) return;
        const int width = logical(client.right), height = logical(client.bottom);
        constexpr int edge = 12, inset = 15, gap = 12;
        const int x = edge + inset, right = width - x, mid = width / 2;
        const int col = mid - inset - x, rx = right - col;

        HDC dc = GetDC(hwnd_);
        auto old = SelectObject(dc, font_);
        TEXTMETRICW tm{};
        GetTextMetricsW(dc, &tm);
        const int line = (tm.tmHeight * 96 + dpi_ - 1) / dpi_;
        const int field = std::max(25, line + 6), btn = std::max(27, line + 8);
        auto wrappedHeight = [&](int id, int available) {
            const auto value = read(control(id));
            RECT r{0, 0, scale(available), 0};
            DrawTextW(dc, value.c_str(), -1, &r, DT_CALCRECT | DT_WORDBREAK | DT_NOPREFIX);
            return std::max<int>(line, (r.bottom * 96 + static_cast<int>(dpi_) - 1) / static_cast<int>(dpi_));
        };
        const int statusHeight = wrappedHeight(status, col);
        const int noteHeight = read(control(scanNote)).empty() ? 0 : wrappedHeight(scanNote, right - x) + 4;
        SelectObject(dc, headingFont_);
        HDWP batch = BeginDeferWindowPos(static_cast<int>(items_.size()));
        auto place = [&](int id, int left, int top, int w, int h) {
            const auto flags = SWP_NOZORDER | SWP_NOACTIVATE;
            const int px = scale(left), py = scale(top), cw = scale(left + w) - px, ch = scale(top + h) - py;
            if (batch) batch = DeferWindowPos(batch, control(id), nullptr, px, py, cw, ch, flags);
            else SetWindowPos(control(id), nullptr, px, py, cw, ch, flags);
        };
        auto heading = [&](int id, int y) {
            SIZE size{};
            const auto name = read(control(id));
            GetTextExtentPoint32W(dc, name.data(), static_cast<int>(name.size()), &size);
            place(id, x, y, logical(size.cx) + 8, line + 3);
        };

        const int controlsY = 29 + line + 5;
        const int searchY = controlsY + field + 8, listY = searchY + btn + 8;
        const bool custom = selection(scope) == 2;
        constexpr int portWidth = 84, subnetWidth = 148;
        const int portX = right - portWidth, cidrX = portX - gap - subnetWidth;
        const int filtersWidth = (custom ? cidrX : portX) - gap - x;
        const int adapterWidth = (filtersWidth - gap) * 44 / 100;
        const int scopeX = x + adapterWidth + gap;
        heading(searchTitle, 6);
        place(adapterLabel, x, 29, adapterWidth, line);
        place(adapter, x, controlsY, adapterWidth, 220);
        place(scopeLabel, scopeX, 29, filtersWidth - adapterWidth - gap, line);
        place(scope, scopeX, controlsY, filtersWidth - adapterWidth - gap, 180);
        if (custom) {
            place(cidrLabel, cidrX, 29, subnetWidth, line);
            place(subnet, cidrX, controlsY, subnetWidth, field);
        }
        ShowWindow(control(cidrLabel), custom ? SW_SHOWNOACTIVATE : SW_HIDE);
        ShowWindow(control(subnet), custom ? SW_SHOWNOACTIVATE : SW_HIDE);
        place(searchPortLabel, portX, 29, portWidth, line);
        place(searchPort, portX, controlsY, portWidth, field);
        place(search, x, searchY, 108, btn);
        const int barX = x + 108 + gap, countX = right - 213;
        for (int id : {progressBar, progressStill}) place(id, barX, searchY + (btn - 14) / 2, countX - gap - barX, 14);
        place(progressText, countX, searchY + (btn - line) / 2, right - countX, line);

        // Anchor the settings grid to the bottom; the list receives any extra window height.
        const int adcY = height - edge - inset - btn, dividerY = adcY - 10;
        const int connectOffset = line + 5 + field + 7, stateOffset = connectOffset + btn + 7;
        const int lastReadOffset = stateOffset + statusHeight + 1;
        const int maintenanceOffset = lastReadOffset + line + 8, infoOffset = maintenanceOffset + btn + 7;
        const int rowPitch = field + 7;
        const int bodyHeight = std::max(infoOffset + 3 * line + 3, 5 * rowPitch + btn);
        const int bodyY = dividerY - 10 - bodyHeight, titleY = bodyY - line - 10;
        const int searchBottom = titleY - 10;
        place(results, x, listY, right - x, std::max(24, searchBottom - 10 - noteHeight - listY));
        place(scanNote, x, searchBottom - noteHeight - 5, right - x, noteHeight);
        heading(configTitle, titleY);

        const int hostWidth = col - gap - portWidth, leftPort = x + hostWidth + gap;
        place(hostLabel, x, bodyY, hostWidth, line);
        place(portLabel, leftPort, bodyY, portWidth, line);
        place(host, x, bodyY + line + 5, hostWidth, field);
        place(port, leftPort, bodyY + line + 5, portWidth, field);
        place(connect, x, bodyY + connectOffset, 102, btn);
        place(cancel, x + 102 + gap, bodyY + connectOffset, 102, btn);
        place(status, x, bodyY + stateOffset, col, statusHeight);
        place(lastRead, x, bodyY + lastReadOffset, col, line);
        place(restart, x, bodyY + maintenanceOffset, 114, btn);
        place(restore, x + 114 + gap, bodyY + maintenanceOffset, 152, btn);
        place(identity, x, bodyY + infoOffset, col, 3 * line + 3);

        constexpr int labelWidth = 110;
        for (int i = 0; i < 5; ++i) {
            const int y = bodyY + i * rowPitch;
            place(firstNetworkLabel + i, rx, y + (field - line) / 2, labelWidth - 4, line);
            place(newIp + i, rx + labelWidth, y, col - labelWidth, field);
        }
        place(networkApply, rx + labelWidth, bodyY + 5 * rowPitch, col - labelWidth, btn);
        constexpr int applyWidth = 76, rateLabelWidth = 126;
        place(rangeLabel, x, adcY + (btn - line) / 2, labelWidth, line);
        place(range, x + labelWidth, adcY + 1, col - labelWidth - gap - applyWidth, 140);
        place(rangeApply, x + col - applyWidth, adcY, applyWidth, btn);
        place(rateLabel, rx, adcY + (btn - line) / 2, rateLabelWidth, line);
        place(rate, rx + rateLabelWidth, adcY + (btn - field) / 2, col - rateLabelWidth - gap - applyWidth, field);
        place(rateApply, right - applyWidth, adcY, applyWidth, btn);

        SelectObject(dc, old);
        ReleaseDC(hwnd_, dc);
        frames_[0] = {scale(edge), scale(6 + line / 2), scale(width - edge), scale(searchBottom)};
        frames_[1] = {scale(edge), scale(titleY + line / 2), scale(width - edge), scale(height - edge)};
        middleX_ = scale(mid);
        dividerY_ = scale(dividerY);
        if (batch) EndDeferWindowPos(batch);
        resizeColumns();
        PostMessageW(hwnd_, fitColumns, 0, 0);
        RedrawWindow(hwnd_, nullptr, nullptr, RDW_INVALIDATE | RDW_ERASE | RDW_ALLCHILDREN);
    }
    void paintSections(HDC dc) const {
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
        RECT horizontal{lower.left + 1, dividerY_, lower.right - 1, dividerY_ + 1};
        FillRect(dc, &vertical, brush);
        FillRect(dc, &horizontal, brush);
    }
    void resizeColumns() {
        HWND list = control(results);
        if (!list) return;
        RECT rect{};
        GetClientRect(list, &rect);
        const int width = std::max(0L, rect.right - 1);
        constexpr int edges[]{0, 24, 48, 77, 100};
        for (int i = 0; i < 4; ++i) {
            const int column = MulDiv(width, edges[i+1], 100) - MulDiv(width, edges[i], 100);
            if (ListView_GetColumnWidth(list, i) != column) ListView_SetColumnWidth(list, i, column);
        }
    }
    void menuColors() {
        HIGHCONTRASTW hc{};
        hc.cbSize = sizeof(hc);
        SystemParametersInfoW(SPI_GETHIGHCONTRAST, sizeof(hc), &hc, 0);
        MENUINFO info{};
        info.cbSize = sizeof(info);
        info.fMask = MIM_BACKGROUND;
        info.hbrBack = GetSysColorBrush((hc.dwFlags & HCF_HIGHCONTRASTON) ? COLOR_MENU : COLOR_BTNFACE);
        SetMenuInfo(GetMenu(hwnd_), &info);
    }
    void enable() {
        const bool offline = phase_ == Phase::offline;
        const bool ready = phase_ == Phase::ready && current_.has_value();
        for (int id : {adapter, scope, searchPort, subnet}) EnableWindow(control(id), !scanning_);
        EnableWindow(control(search), !options_.empty() && !stopping_);
        set(search, tr(scanning_ ? L"停止搜索 / Stop search" : L"搜索 / Search"));
        for (int id : {host, port, connect}) EnableWindow(control(id), offline);
        EnableWindow(control(cancel), !offline);
        for (int id : {newIp, newPort, gateway, mask, mac, restart, restore, range, rate, rangeApply, rateApply})
            EnableWindow(control(id), ready);
        const bool staged = phase_ == Phase::restartPending;
        EnableWindow(control(networkApply), staged || (ready && (dirty_.contains(newIp) ||
            dirty_.contains(newPort) || dirty_.contains(mask) || dirty_.contains(gateway) || dirty_.contains(mac))));
        set(networkApply, tr(staged ? L"重启生效 / Restart to apply" : L"应用网络 / Apply network"));
    }
    void renderDeviceDetails() {
        auto value = [&](const Id& id) { return current_ ? formatHex(id, L' ') : std::wstring(L"—"); };
        const Info empty{};
        const auto& info = current_ ? *current_ : empty;
        set(lastRead, tr(L"最后回读 / Last read") + L"  " + (current_ ? readTime_ : L"—"));
        set(identity, tr(L"设备 ID / Device ID") + L"  " + value(info.id) + L"\r\n" +
            tr(L"硬件 / Hardware") + L"  " + value(info.hardware) + L"     " + tr(L"固件 / Firmware") +
            L"  " + value(info.firmware) + L"\r\n" + tr(L"启动次数 / Boot count") + L"  " +
            (current_ ? std::to_wstring(info.boot) : L"—") + L"     DIV  " +
            (current_ ? std::to_wstring(info.divider) : L"—"));
    }
    void renderInfo(const Info& info) {
        const auto& net = pending_ ? *pending_ : info.network;
        renderDeviceDetails();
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
        PostMessageW(hwnd_, fitColumns, 0, 0);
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
                    renderDeviceDetails();
                }
                break;
            case EventKind::snapshot: {
                SYSTEMTIME now{};
                GetLocalTime(&now);
                wchar_t clock[12]{};
                std::swprintf(clock, 12, L"%02u:%02u:%02u", now.wHour, now.wMinute, now.wSecond);
                readTime_ = clock;
                clearApplied(event.applied);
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
                clearApplied(event.applied);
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
    void clearApplied(Fields fields) {
        constexpr int ids[]{newIp, newPort, gateway, mask, mac, range, rate};
        for (int i = 0; i < 7; ++i) if (fields & (1u << i)) dirty_.erase(ids[i]);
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
        renderProgress();
        session_->startScan(selected, *p, std::move(ranges), scanSettings_);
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
        Job job{Action::connect, target};
        submit(job);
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
        if (id == about) { aboutDialog(hwnd_, english_, update_); return; }
        if (id == adapter && notification == CBN_SELCHANGE && selection(adapter) >= 0)
            savePreference(L"Adapter", options_[selection(adapter)].key);
        if (id == scope && notification == CBN_SELCHANGE) { arrange(); return; }
        const bool edited = ((id >= newIp && id <= mac) || id == rate) && notification == EN_CHANGE;
        if (edited || (id == range && notification == CBN_SELCHANGE)) {
            if (!filling_ && current_ && phase_ == Phase::ready) {
                dirty_.insert(id);
                enable();
            }
            return;
        }
        if (notification != BN_CLICKED) return;
        switch (id) {
        case search: findDevices(); break;
        case connect: connectDevice(); break;
        case cancel: session_->cancel(); break;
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
        case WM_SIZE: arrange(); return 0;
        case WM_PAINT: {
            PAINTSTRUCT paint{};
            HDC dc = BeginPaint(hwnd_, &paint);
            paintSections(dc);
            EndPaint(hwnd_, &paint);
            return 0;
        }
        case WM_PRINTCLIENT:
            DefWindowProcW(hwnd_, message, wparam, lparam);
            paintSections(reinterpret_cast<HDC>(wparam));
            return 0;
        case fitColumns: resizeColumns(); return 0;
        case WM_SYSCOLORCHANGE:
            menuColors();
            SendMessageW(control(progressStill), PBM_SETBARCOLOR, 0, GetSysColor(COLOR_GRAYTEXT));
            DrawMenuBar(hwnd_);
            return 0;
        case WM_GETMINMAXINFO: {
            auto* info = reinterpret_cast<MINMAXINFO*>(lparam);
            RECT rect{0, 0, scale(baseWidth), scale(baseHeight)};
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
            if (pending_ && appMessage(hwnd_, tr(L"有待验证的网络设置，仍要关闭？ / Close with pending network settings?").c_str(),
                tr(L"关闭 / Close").c_str(), true) != IDOK) return 0;
            DestroyWindow(hwnd_);
            return 0;
        }
        case WM_DESTROY: session_.reset(); PostQuitMessage(0); return 0;
        default: return DefWindowProcW(hwnd_, message, wparam, lparam);
        }
    }
    HWND hwnd_{};
    HFONT font_{}, headingFont_{};
    RECT frames_[2]{};
    int middleX_{}, dividerY_{};
    UINT dpi_{96};
    bool elevated_{}, english_{}, scanning_{}, stopping_{}, filling_{};
    AddressService* service_{};
    ScanSettings scanSettings_{};
    HMENU settingsMenu_{}, languageMenu_{}, helpMenu_{};
    AboutActions& update_;
    std::set<int> dirty_;
    ScanProgress progress_;
    std::wstring readTime_, statusText_{L"未连接 / Disconnected"};
    Phase phase_{Phase::offline};
    std::vector<Item> items_;
    std::vector<Adapter> options_;
    std::vector<Hit> hits_;
    std::optional<Info> current_;
    std::optional<Network> pending_, previous_;
    std::unique_ptr<Session> session_;
};
}

int e1682::runWindow(HINSTANCE instance, int show, bool elevated, AddressService* service, AboutActions& update) {
    INITCOMMONCONTROLSEX controls{sizeof(controls), ICC_LISTVIEW_CLASSES | ICC_STANDARD_CLASSES | ICC_PROGRESS_CLASS | ICC_LINK_CLASS};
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
    Window window(elevated, service, update);
    RECT rect{0, 0, MulDiv(baseWidth, dpi, 96), MulDiv(baseHeight, dpi, 96)};
    AdjustWindowRectExForDpi(&rect, WS_OVERLAPPEDWINDOW, TRUE, 0, dpi);
    HWND hwnd = CreateWindowExW(0, windowClass,
        L"E1682 配置工具",
        WS_OVERLAPPEDWINDOW | WS_CLIPCHILDREN, CW_USEDEFAULT, CW_USEDEFAULT, rect.right - rect.left,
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
}
