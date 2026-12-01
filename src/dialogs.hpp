#pragma once
#include "session.hpp"
#include "update.hpp"
#include <future>

namespace e1682 {
bool scanDialog(HWND owner, bool english, ScanSettings& settings);
Fields restoreDialog(HWND owner, bool english);
bool openBrowser(HWND owner, const std::wstring& url);
struct AboutActions {
    std::future<UpdateResult> result;
    UpdateResult (*check)() = checkUpdate;
    bool (*open)(HWND, const std::wstring&) = openBrowser;
};
void aboutDialog(HWND owner, bool english, AboutActions& actions);
}
