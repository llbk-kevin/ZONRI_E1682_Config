#pragma once
#include <windows.h>
#include <commctrl.h>
#include <algorithm>
#include "dialogs.h"

namespace e1682 {
inline int controlHeight(int lineHeight) { return std::max(25, lineHeight + 6); }
inline LOGFONTW messageFont(UINT dpi) {
    NONCLIENTMETRICSW metrics{};
    metrics.cbSize = sizeof(metrics);
    SystemParametersInfoForDpi(SPI_GETNONCLIENTMETRICS, sizeof(metrics), &metrics, 0, dpi);
    return metrics.lfMessageFont;
}
inline HICON appIcon(int pixels) {
    return static_cast<HICON>(LoadImageW(GetModuleHandleW(nullptr), MAKEINTRESOURCEW(IDI_E1682),
                                        IMAGE_ICON, pixels, pixels, LR_SHARED));
}
inline void setWindowIcons(HWND window, UINT dpi) {
    SendMessageW(window, WM_SETICON, ICON_SMALL,
                 reinterpret_cast<LPARAM>(appIcon(GetSystemMetricsForDpi(SM_CXSMICON, dpi))));
    SendMessageW(window, WM_SETICON, ICON_BIG,
                 reinterpret_cast<LPARAM>(appIcon(GetSystemMetricsForDpi(SM_CXICON, dpi))));
}
inline int appMessage(HWND owner, const wchar_t* message, const wchar_t* title, bool confirm) {
    TASKDIALOGCONFIG dialog{};
    dialog.cbSize = sizeof(dialog);
    dialog.hwndParent = owner;
    dialog.dwFlags = TDF_POSITION_RELATIVE_TO_WINDOW | TDF_ALLOW_DIALOG_CANCELLATION;
    dialog.dwCommonButtons = TDCBF_OK_BUTTON | (confirm ? TDCBF_CANCEL_BUTTON : 0);
    dialog.nDefaultButton = confirm ? IDCANCEL : IDOK;
    dialog.pszWindowTitle = title;
    dialog.pszMainIcon = confirm ? TD_WARNING_ICON : TD_ERROR_ICON;
    dialog.pszContent = message;
    dialog.pfCallback = [](HWND hwnd, UINT msg, WPARAM, LPARAM, LONG_PTR) -> HRESULT {
        if (msg == TDN_CREATED) setWindowIcons(hwnd, GetDpiForWindow(hwnd));
        return S_OK;
    };
    int answer = IDCANCEL;
    if (SUCCEEDED(TaskDialogIndirect(&dialog, &answer, nullptr, nullptr))) return answer;
    return MessageBoxW(owner, message, title, confirm ? MB_OKCANCEL | MB_ICONWARNING | MB_DEFBUTTON2 : MB_OK | MB_ICONERROR);
}
}
