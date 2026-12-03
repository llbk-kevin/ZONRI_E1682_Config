#pragma once
#include "dialogs.hpp"
#include "session.hpp"
#include <optional>
#include <span>

namespace e1682 {
RECT centerWindowInWorkArea(RECT window, RECT work);
std::optional<POINT> windowRecoveryOrigin(RECT outer, RECT caption, std::span<const RECT> previous,
                                         std::span<const RECT> current, RECT destination);
int runWindow(HINSTANCE instance, int show, bool elevated, NetworkService* service, AboutActions& update,
              Session::OpenDevice openDevice = {});
}
