#pragma once
#include "dialogs.hpp"
namespace e1682 {
RECT fitWindowToWorkArea(RECT window, RECT work, bool center);
int runWindow(HINSTANCE instance, int show, bool elevated, NetworkService* service, AboutActions& update);
}
