#include "dialogs.hpp"
#include "appearance.hpp"
#include <commctrl.h>
#include <algorithm>
#include "version.h"
#include <shellapi.h>
#include <array>
#include <cwchar>

#ifndef LM_GETIDEALSIZE
#define LM_GETIDEALSIZE LM_GETIDEALHEIGHT
#endif

namespace e1682 {
namespace {
struct Dialog {
    bool en;
    ScanSettings settings{};
    Fields fields{};
    AboutActions* actions{};
    bool waiting{};
    HFONT nameFont{}, bodyFont{};
    UINT dpi{96};
    COLORREF statusColor{};
    bool customStatusColor{};
    const wchar_t* tr(const wchar_t* zh, const wchar_t* english) const { return en ? english : zh; }
};
constexpr UINT refreshDialogLayout = WM_APP + 10;

void applyDialogFont(HWND hwnd, Dialog& d) {
    const auto style = messageFont(d.dpi);
    const auto previous = d.bodyFont;
    d.bodyFont = CreateFontIndirectW(&style);
    for (HWND child = GetWindow(hwnd, GW_CHILD); child; child = GetWindow(child, GW_HWNDNEXT))
        SendMessageW(child, WM_SETFONT, reinterpret_cast<WPARAM>(d.bodyFont), FALSE);
    DeleteObject(previous);
}
void placeDialogControl(HWND hwnd, int id, int x, int y, int width, int height) {
    SetWindowPos(GetDlgItem(hwnd, id), nullptr, x, y, width, height, SWP_NOZORDER | SWP_NOACTIVATE);
}

class DialogMetrics {
public:
    DialogMetrics(HWND hwnd, const Dialog& d) : hwnd_(hwnd), dpi_(d.dpi), dc_(GetDC(hwnd)) {
        old_ = SelectObject(dc_, d.bodyFont);
        TEXTMETRICW tm{};
        GetTextMetricsW(dc_, &tm);
        line = tm.tmHeight;
        const int dpi = static_cast<int>(dpi_);
        buttonHeight = scale(controlHeight((line * 96 + dpi - 1) / dpi));
    }
    ~DialogMetrics() { SelectObject(dc_, old_); ReleaseDC(hwnd_, dc_); }
    int scale(int value) const { return MulDiv(value, dpi_, 96); }
    int buttonWidth(std::initializer_list<const wchar_t*> names) const {
        int width = scale(76);
        for (auto name : names) {
            SIZE size{};
            GetTextExtentPoint32W(dc_, name, lstrlenW(name), &size);
            width = std::max(width, static_cast<int>(size.cx) + scale(24));
        }
        return width;
    }
    int line{}, buttonHeight{};
private:
    HWND hwnd_;
    UINT dpi_;
    HDC dc_;
    HGDIOBJ old_{};
};

void layoutFooterButtons(HWND hwnd, const DialogMetrics& metrics, int width, int y,
                         int left, int leftWidth, int secondary, int secondaryWidth, int primaryWidth) {
    const int margin = metrics.scale(14), gap = metrics.scale(8);
    int x = width - margin;
    if (secondary) {
        x -= secondaryWidth;
        placeDialogControl(hwnd, secondary, x, y, secondaryWidth, metrics.buttonHeight);
        x -= gap;
    }
    placeDialogControl(hwnd, IDOK, x - primaryWidth, y, primaryWidth, metrics.buttonHeight);
    if (left) placeDialogControl(hwnd, left, margin, y, leftWidth, metrics.buttonHeight);
}

void layoutExistingFooter(HWND hwnd, Dialog& d, int footer, int left = 0) {
    DialogMetrics metrics(hwnd, d);
    RECT client{}, divider{};
    GetClientRect(hwnd, &client);
    GetWindowRect(GetDlgItem(hwnd, footer), &divider);
    MapWindowPoints(nullptr, hwnd, reinterpret_cast<POINT*>(&divider), 2);
    const int y = divider.bottom + (client.bottom - divider.bottom - metrics.buttonHeight) / 2;
    layoutFooterButtons(hwnd, metrics, client.right, y, left,
        left ? metrics.buttonWidth({L"恢复推荐值", L"Use recommended"}) : 0,
        left ? IDCANCEL : 0, metrics.buttonWidth({L"取消", L"Cancel"}),
        metrics.buttonWidth({L"保存", L"Save", L"确定", L"OK"}));
}

bool highContrast() {
    HIGHCONTRASTW hc{};
    hc.cbSize = sizeof(hc);
    return SystemParametersInfoW(SPI_GETHIGHCONTRAST, sizeof(hc), &hc, 0) && (hc.dwFlags & HCF_HIGHCONTRASTON) != 0;
}
BOOL paintDialogSurface(HWND hwnd, HDC dc, int footerId) {
    RECT rect{}, footer{};
    GetClientRect(hwnd, &rect);
    GetWindowRect(GetDlgItem(hwnd, footerId), &footer);
    MapWindowPoints(nullptr, hwnd, reinterpret_cast<POINT*>(&footer), 2);
    FillRect(dc, &rect, GetSysColorBrush(COLOR_WINDOW));
    rect.top = footer.top;
    FillRect(dc, &rect, GetSysColorBrush(COLOR_BTNFACE));
    return TRUE;
}
void centerOnOwner(HWND hwnd) {
    const auto owner = GetWindow(hwnd, GW_OWNER);
    RECT parent{}, dialog{};
    MONITORINFO monitor{};
    monitor.cbSize = sizeof(monitor);
    if (!GetWindowRect(owner, &parent) || !GetWindowRect(hwnd, &dialog) ||
        !GetMonitorInfoW(MonitorFromWindow(owner, MONITOR_DEFAULTTONEAREST), &monitor)) return;
    auto center = [](LONG first, LONG last, LONG size, LONG workStart, LONG workEnd) {
        return std::clamp(first + (last - first - size) / 2, workStart, std::max(workStart, workEnd - size));
    };
    const auto& work = monitor.rcWork;
    SetWindowPos(hwnd, nullptr, center(parent.left, parent.right, dialog.right - dialog.left, work.left, work.right),
                 center(parent.top, parent.bottom, dialog.bottom - dialog.top, work.top, work.bottom),
                 0, 0, SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
}
Dialog* context(HWND hwnd, UINT msg, WPARAM w, LPARAM param) {
    if (msg == WM_INITDIALOG) SetWindowLongPtrW(hwnd, DWLP_USER, param);
    auto d = reinterpret_cast<Dialog*>(GetWindowLongPtrW(hwnd, DWLP_USER));
    if (d && (msg == WM_INITDIALOG || msg == WM_DPICHANGED)) {
        if (msg == WM_INITDIALOG) centerOnOwner(hwnd);
        d->dpi = msg == WM_INITDIALOG ? GetDpiForWindow(hwnd) : HIWORD(w);
        setWindowIcons(hwnd, d->dpi);
    }
    return d;
}
void caption(HWND hwnd, int id, const wchar_t* text) { SetDlgItemTextW(hwnd, id, text); }
void fillScan(HWND hwnd, const ScanSettings& settings) {
    SetDlgItemInt(hwnd, IDC_WORKERS, settings.concurrency, FALSE);
    SetDlgItemInt(hwnd, IDC_INTERVAL, settings.intervalMs, FALSE);
}
INT_PTR CALLBACK scanProc(HWND hwnd, UINT msg, WPARAM w, LPARAM param) {
    const auto d = context(hwnd, msg, w, param);
    if (!d) return FALSE;
    if (msg == WM_INITDIALOG) {
        SetWindowTextW(hwnd, d->tr(L"搜索参数", L"Search settings"));
        caption(hwnd, IDC_LABEL1, d->tr(L"并发数（1–64）", L"Concurrent probes (1–64)"));
        caption(hwnd, IDC_LABEL2, d->tr(L"发起间隔（14–1000 ms）", L"Start interval (14–1000 ms)"));
        caption(hwnd, IDC_RECOMMENDED, d->tr(L"恢复推荐值", L"Use recommended"));
        caption(hwnd, IDOK, d->tr(L"保存", L"Save"));
        caption(hwnd, IDCANCEL, d->tr(L"取消", L"Cancel"));
        fillScan(hwnd, d->settings);
        applyDialogFont(hwnd, *d);
        layoutExistingFooter(hwnd, *d, IDC_SCAN_FOOTER, IDC_RECOMMENDED);
        return TRUE;
    }
    if (msg == WM_CTLCOLORDLG) return reinterpret_cast<INT_PTR>(GetSysColorBrush(COLOR_WINDOW));
    if (msg == WM_CTLCOLORSTATIC) {
        auto dc = reinterpret_cast<HDC>(w);
        const int id = GetDlgCtrlID(reinterpret_cast<HWND>(param));
        SetBkColor(dc, GetSysColor(COLOR_WINDOW));
        SetTextColor(dc, (!highContrast() && id == IDC_DIALOG_STATUS)
                             ? RGB(185, 28, 28)
                             : GetSysColor(COLOR_WINDOWTEXT));
        return reinterpret_cast<INT_PTR>(GetSysColorBrush(COLOR_WINDOW));
    }
    if (msg == WM_ERASEBKGND) return paintDialogSurface(hwnd, reinterpret_cast<HDC>(w), IDC_SCAN_FOOTER);
    if (msg == WM_DPICHANGED) PostMessageW(hwnd, refreshDialogLayout, 0, 0);
    if (msg == refreshDialogLayout) {
        applyDialogFont(hwnd, *d);
        layoutExistingFooter(hwnd, *d, IDC_SCAN_FOOTER, IDC_RECOMMENDED);
        return TRUE;
    }
    if (msg == WM_DESTROY) DeleteObject(d->bodyFont);
    if (msg == WM_COMMAND) {
        if ((LOWORD(w) == IDC_WORKERS || LOWORD(w) == IDC_INTERVAL) && HIWORD(w) == EN_CHANGE) {
            caption(hwnd, IDC_DIALOG_STATUS, L"");
            return TRUE;
        }
        switch (LOWORD(w)) {
        case IDC_RECOMMENDED: fillScan(hwnd, {}); caption(hwnd, IDC_DIALOG_STATUS, L""); return TRUE;
        case IDOK: {
            BOOL a{}, b{};
            ScanSettings value{GetDlgItemInt(hwnd, IDC_WORKERS, &a, FALSE),
                               GetDlgItemInt(hwnd, IDC_INTERVAL, &b, FALSE)};
            if (!a || !b || !value.valid()) {
                caption(hwnd, IDC_DIALOG_STATUS, d->tr(L"请输入范围内的整数。", L"Enter integers within the indicated ranges."));
                return TRUE;
            }
            d->settings = value;
            EndDialog(hwnd, IDOK);
            return TRUE;
        }
        case IDCANCEL: EndDialog(hwnd, IDCANCEL); return TRUE;
        }
    }
    return FALSE;
}
void restoreHeaderFont(HWND hwnd, Dialog& d) {
    auto font = messageFont(d.dpi);
    font.lfWeight = FW_SEMIBOLD;
    const auto old = d.nameFont;
    d.nameFont = CreateFontIndirectW(&font);
    for (int id : {IDC_LABEL1, IDC_LABEL2})
        SendDlgItemMessageW(hwnd, id, WM_SETFONT, reinterpret_cast<WPARAM>(d.nameFont), TRUE);
    DeleteObject(old);
}
void layoutRestore(HWND hwnd, Dialog& d) {
    applyDialogFont(hwnd, d);
    restoreHeaderFont(hwnd, d);
    DialogMetrics metrics(hwnd, d);
    const int margin = metrics.scale(14), rowGap = metrics.scale(3);
    const int rowHeight = metrics.line + metrics.scale(4);
    const int firstRow = margin + metrics.line + metrics.scale(7);
    const int buttonY = firstRow + 7 * (rowHeight + rowGap) + metrics.scale(8);
    const int minimumButton = metrics.buttonWidth({L"全选", L"取消全选", L"Select all", L"Clear all",
                                                    L"恢复所选 (7)", L"Restore selected (7)"});
    const int buttonGap = metrics.scale(8);
    const int width = std::max(metrics.scale(360), 2 * (margin + minimumButton) + buttonGap);
    const int buttonWidth = (width - 2 * margin - buttonGap) / 2;
    const int secondColumn = width * 47 / 100, columnGap = metrics.scale(8);
    const int firstWidth = secondColumn - margin - columnGap, secondWidth = width - secondColumn - margin;
    placeDialogControl(hwnd, IDC_LABEL1, margin, margin, firstWidth, metrics.line);
    placeDialogControl(hwnd, IDC_LABEL2, secondColumn, margin, secondWidth, metrics.line);
    constexpr int values[]{640, 641, 642, 643, IDC_MAC_TARGET, IDC_RANGE_TARGET, 646};
    for (int i = 0; i < 7; ++i) {
        const int y = firstRow + i * (rowHeight + rowGap);
        placeDialogControl(hwnd, IDC_FIRST_FIELD + i, margin, y, firstWidth, rowHeight);
        placeDialogControl(hwnd, values[i], secondColumn, y, secondWidth, rowHeight);
    }
    placeDialogControl(hwnd, IDC_SELECT_ALL, margin, buttonY, buttonWidth, metrics.buttonHeight);
    placeDialogControl(hwnd, IDOK, width - margin - buttonWidth, buttonY, buttonWidth, metrics.buttonHeight);
    RECT outer{0, 0, width, buttonY + metrics.buttonHeight + margin};
    AdjustWindowRectExForDpi(&outer, GetWindowLongW(hwnd, GWL_STYLE), FALSE,
                            GetWindowLongW(hwnd, GWL_EXSTYLE), d.dpi);
    SetWindowPos(hwnd, nullptr, 0, 0, outer.right - outer.left, outer.bottom - outer.top,
                 SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE);
    centerOnOwner(hwnd);
    RedrawWindow(hwnd, nullptr, nullptr, RDW_INVALIDATE | RDW_ERASE | RDW_ALLCHILDREN);
}
void restoreSelection(HWND hwnd, Dialog& d) {
    d.fields = 0;
    int count = 0;
    for (int i = 0; i < 7; ++i) {
        if (IsDlgButtonChecked(hwnd, IDC_FIRST_FIELD + i) == BST_CHECKED) {
            d.fields |= 1u << i;
            ++count;
        }
    }
    const auto label = d.fields == 0x7f ? d.tr(L"取消全选", L"Clear all") : d.tr(L"全选", L"Select all");
    caption(hwnd, IDC_SELECT_ALL, label);
    std::wstring okLabel = d.tr(L"恢复所选", L"Restore selected");
    if (count > 0) okLabel += L" (" + std::to_wstring(count) + L")";
    caption(hwnd, IDOK, okLabel.c_str());
    EnableWindow(GetDlgItem(hwnd, IDOK), d.fields != 0);
}
INT_PTR CALLBACK restoreProc(HWND hwnd, UINT msg, WPARAM w, LPARAM param) {
    const auto d = context(hwnd, msg, w, param);
    if (!d) return FALSE;
    if (msg == WM_INITDIALOG) {
        SetWindowTextW(hwnd, d->tr(L"恢复默认设置", L"Restore default settings"));
        caption(hwnd, IDC_LABEL1, d->tr(L"参数", L"Parameter"));
        caption(hwnd, IDC_LABEL2, d->tr(L"恢复为", L"Restore to"));
        const wchar_t* names[]{d->tr(L"IP 地址", L"IP address"), d->tr(L"端口", L"Port"),
            d->tr(L"网关", L"Gateway"), d->tr(L"子网掩码", L"Subnet mask"), d->tr(L"MAC 地址", L"MAC address"),
            d->tr(L"输入量程", L"Input range"), d->tr(L"采样率", L"Sample rate")};
        for (int i = 0; i < 7; ++i) caption(hwnd, IDC_FIRST_FIELD+i, names[i]);
        caption(hwnd, IDC_RANGE_TARGET, L"±10 V");
        caption(hwnd, IDC_MAC_TARGET, d->tr(L"设备预存 MAC", L"Device's stored MAC"));
        layoutRestore(hwnd, *d);
        restoreSelection(hwnd, *d);
        return TRUE;
    }
    if (msg == WM_DPICHANGED) PostMessageW(hwnd, refreshDialogLayout, 0, 0);
    if (msg == refreshDialogLayout) { layoutRestore(hwnd, *d); return TRUE; }
    if (msg == WM_CTLCOLORDLG) return reinterpret_cast<INT_PTR>(GetSysColorBrush(COLOR_BTNFACE));
    if (msg == WM_CTLCOLORSTATIC || msg == WM_CTLCOLORBTN) {
        auto dc = reinterpret_cast<HDC>(w);
        SetBkColor(dc, GetSysColor(COLOR_BTNFACE));
        SetTextColor(dc, GetSysColor(COLOR_BTNTEXT));
        return reinterpret_cast<INT_PTR>(GetSysColorBrush(COLOR_BTNFACE));
    }
    if (msg == WM_DESTROY) { DeleteObject(d->nameFont); DeleteObject(d->bodyFont); }
    if (msg == WM_CLOSE || (msg == WM_COMMAND && LOWORD(w) == IDCANCEL)) {
        EndDialog(hwnd, IDCANCEL);
        return TRUE;
    }
    if (msg == WM_COMMAND) {
        if (LOWORD(w) == IDC_SELECT_ALL && HIWORD(w) == BN_CLICKED) {
            const UINT state = d->fields == 0x7f ? BST_UNCHECKED : BST_CHECKED;
            for (int i = 0; i < 7; ++i) CheckDlgButton(hwnd, IDC_FIRST_FIELD + i, state);
            restoreSelection(hwnd, *d);
            return TRUE;
        }
        if (LOWORD(w) >= IDC_FIRST_FIELD && LOWORD(w) < IDC_FIRST_FIELD + 7 && HIWORD(w) == BN_CLICKED) {
            restoreSelection(hwnd, *d);
            return TRUE;
        }
        if (LOWORD(w) == IDOK && d->fields) {
            EndDialog(hwnd, IDOK);
            return TRUE;
        }
    }
    return FALSE;
}
void aboutLayout(HWND hwnd, Dialog& d) {
    const auto dpi = d.dpi;
    applyDialogFont(hwnd, d);
    HWND name = GetDlgItem(hwnd, IDC_ABOUT_NAME), links = GetDlgItem(hwnd, IDC_ABOUT_LINKS);
    auto font = messageFont(dpi);
    font.lfHeight = -MulDiv(16, dpi, 72);
    font.lfWeight = FW_SEMIBOLD;
    const auto old = d.nameFont;
    d.nameFont = CreateFontIndirectW(&font);
    SendMessageW(name, WM_SETFONT, reinterpret_cast<WPARAM>(d.nameFont), TRUE);
    DeleteObject(old);

    RECT client{}, row{};
    GetClientRect(hwnd, &client);
    GetWindowRect(links, &row);
    MapWindowPoints(nullptr, hwnd, reinterpret_cast<POINT*>(&row), 2);
    SIZE ideal{};
    SendMessageW(links, LM_GETIDEALSIZE, client.right, reinterpret_cast<LPARAM>(&ideal));
    if (ideal.cx > 0)
        SetWindowPos(links, nullptr, (client.right - ideal.cx) / 2, row.top, ideal.cx,
                     std::max(ideal.cy, row.bottom - row.top), SWP_NOZORDER | SWP_NOACTIVATE);
    layoutExistingFooter(hwnd, d, IDC_ABOUT_FOOTER);
}
void enableUpdateLink(HWND hwnd, bool enabled) {
    LITEM item{};
    item.mask = LIF_ITEMINDEX | LIF_STATE;
    item.iLink = 1;
    item.stateMask = LIS_ENABLED;
    item.state = enabled ? LIS_ENABLED : 0;
    SendDlgItemMessageW(hwnd, IDC_ABOUT_LINKS, LM_SETITEM, 0, reinterpret_cast<LPARAM>(&item));
}
INT_PTR CALLBACK aboutProc(HWND hwnd, UINT msg, WPARAM w, LPARAM param) {
    const auto d = context(hwnd, msg, w, param);
    if (!d) return FALSE;
    constexpr UINT refreshLayout = WM_APP + 10;
    if (msg == WM_INITDIALOG) {
        SetWindowTextW(hwnd, d->tr(L"关于 E1682 配置工具", L"About E1682 Configuration"));
        caption(hwnd, IDC_ABOUT_NAME, d->tr(L"E1682 配置工具", L"E1682 Configuration"));
        caption(hwnd, IDC_VERSION, d->tr(L"版本 " E1682_VERSION_W, L"Version " E1682_VERSION_W));
        caption(hwnd, IDC_ABOUT_LINKS, d->tr(L"<a>GitHub 仓库</a>   ·   <a>检查更新</a>",
                                             L"<a>GitHub repository</a>   ·   <a>Check for updates</a>"));
        caption(hwnd, IDOK, d->tr(L"确定", L"OK"));
        aboutLayout(hwnd, *d);
        SetFocus(GetDlgItem(hwnd, IDOK));
        return FALSE;
    }
    if (msg == WM_DPICHANGED) PostMessageW(hwnd, refreshLayout, 0, 0);
    if (msg == refreshLayout) { aboutLayout(hwnd, *d); return TRUE; }
    if (msg == WM_CTLCOLORDLG) return reinterpret_cast<INT_PTR>(GetSysColorBrush(COLOR_WINDOW));
    if (msg == WM_CTLCOLORSTATIC) {
        auto dc = reinterpret_cast<HDC>(w);
        const int id = GetDlgCtrlID(reinterpret_cast<HWND>(param));
        SetBkColor(dc, GetSysColor(COLOR_WINDOW));
        COLORREF color = GetSysColor(COLOR_WINDOWTEXT);
        if (!highContrast()) {
            if (id == IDC_VERSION) color = RGB(96, 104, 116);
            else if (id == IDC_DIALOG_STATUS && d->customStatusColor) color = d->statusColor;
        }
        SetTextColor(dc, color);
        return reinterpret_cast<INT_PTR>(GetSysColorBrush(COLOR_WINDOW));
    }
    if (msg == WM_ERASEBKGND) return paintDialogSurface(hwnd, reinterpret_cast<HDC>(w), IDC_ABOUT_FOOTER);
    if (msg == WM_DRAWITEM && w == IDC_ABOUT_ICON) {
        auto& item = *reinterpret_cast<DRAWITEMSTRUCT*>(param);
        const auto& r = item.rcItem;
        FillRect(item.hDC, &r, GetSysColorBrush(COLOR_WINDOW));
        const int size = std::min<int>(MulDiv(78, d->dpi, 96), r.bottom - r.top);
        DrawIconEx(item.hDC, (r.left + r.right - size) / 2, (r.top + r.bottom - size) / 2,
                   appIcon(size), size, size, 0, nullptr, DI_NORMAL);
        return TRUE;
    }
    if (msg == WM_NOTIFY) {
        const auto& link = *reinterpret_cast<NMHDR*>(param);
        if (link.idFrom != IDC_ABOUT_LINKS || (link.code != NM_CLICK && link.code != NM_RETURN)) return FALSE;
        if (reinterpret_cast<NMLINK*>(param)->item.iLink == 0) {
            if (!d->actions->open(hwnd, repositoryUrl)) {
                d->customStatusColor = true;
                d->statusColor = RGB(185, 28, 28);
                caption(hwnd, IDC_DIALOG_STATUS, d->tr(L"无法打开浏览器", L"Could not open browser"));
                InvalidateRect(GetDlgItem(hwnd, IDC_DIALOG_STATUS), nullptr, TRUE);
            }
        } else if (!d->waiting) {
            if (!d->actions->result.valid() || d->actions->result.wait_for(0ms) == std::future_status::ready)
                d->actions->result = std::async(std::launch::async, d->actions->check);
            d->waiting = true;
            d->customStatusColor = true;
            d->statusColor = RGB(96, 104, 116);
            caption(hwnd, IDC_DIALOG_STATUS, d->tr(L"正在检查…", L"Checking…"));
            InvalidateRect(GetDlgItem(hwnd, IDC_DIALOG_STATUS), nullptr, TRUE);
            enableUpdateLink(hwnd, false);
            SetTimer(hwnd, 1, 100, nullptr);
        }
        return TRUE;
    }
    if (msg == WM_COMMAND && (LOWORD(w) == IDOK || LOWORD(w) == IDCANCEL)) {
        EndDialog(hwnd, IDOK);
        return TRUE;
    }
    if (msg == WM_DESTROY) { DeleteObject(d->nameFont); DeleteObject(d->bodyFont); }
    if (msg == WM_TIMER && w == 1 && d->waiting && d->actions->result.wait_for(0ms) == std::future_status::ready) {
        KillTimer(hwnd, 1);
        d->waiting = false;
        enableUpdateLink(hwnd, true);
        UpdateResult result;
        try { result = d->actions->result.get(); } catch (...) {}
        std::wstring status;
        d->customStatusColor = true;
        switch (result.state) {
        case UpdateState::current:
            status = d->tr(L"已是最新版", L"You have the latest version");
            d->statusColor = RGB(16, 124, 65);
            break;
        case UpdateState::ahead:
            status = d->tr(L"本地版本高于最新正式版 ", L"Local version is newer than ") + result.tag;
            d->statusColor = RGB(0, 95, 184);
            break;
        case UpdateState::newer:
            status = d->tr(L"发现新版 ", L"New version ") + result.tag;
            d->statusColor = RGB(16, 124, 65);
            if (!d->actions->open(hwnd, std::wstring(repositoryUrl) + L"/releases/tag/" + result.tag)) {
                status += d->tr(L"，无法打开浏览器", L", browser could not open");
                d->statusColor = RGB(185, 28, 28);
            }
            break;
        default:
            status = d->tr(L"检查失败，请重试", L"Update check failed. Try again.");
            d->statusColor = RGB(185, 28, 28);
            break;
        }
        caption(hwnd, IDC_DIALOG_STATUS, status.c_str());
        InvalidateRect(GetDlgItem(hwnd, IDC_DIALOG_STATUS), nullptr, TRUE);
        return TRUE;
    }
    return FALSE;
}
}
bool scanDialog(HWND owner, bool en, ScanSettings& settings) {
    Dialog data{en, settings};
    if (DialogBoxParamW(GetModuleHandleW(nullptr), MAKEINTRESOURCEW(IDD_SCAN), owner, scanProc,
                        reinterpret_cast<LPARAM>(&data)) != IDOK) return false;
    settings = data.settings;
    return true;
}
Fields restoreDialog(HWND owner, bool en) {
    Dialog data{en};
    return DialogBoxParamW(GetModuleHandleW(nullptr), MAKEINTRESOURCEW(IDD_RESTORE), owner, restoreProc,
                           reinterpret_cast<LPARAM>(&data)) == IDOK ? data.fields : 0;
}
bool openBrowser(HWND owner, const std::wstring& url) {
    return reinterpret_cast<INT_PTR>(ShellExecuteW(owner, L"open", url.c_str(), nullptr, nullptr, SW_SHOWNORMAL)) > 32;
}
void aboutDialog(HWND owner, bool en, AboutActions& actions) {
    Dialog data{en};
    data.actions = &actions;
    DialogBoxParamW(GetModuleHandleW(nullptr), MAKEINTRESOURCEW(IDD_ABOUT), owner, aboutProc,
                    reinterpret_cast<LPARAM>(&data));
}
}
