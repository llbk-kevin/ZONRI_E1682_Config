#include "window.hpp"
#include "appearance.hpp"
#include "elevation.hpp"
#include <shellapi.h>

using namespace e1682;

int WINAPI wWinMain(HINSTANCE instance, HINSTANCE, PWSTR, int show) {
    try {
        Winsock library;
        int argc = 0;
        auto argv = CommandLineToArgvW(GetCommandLineW(), &argc);
        const std::wstring arguments = argv && argc > 1 ? argv[1] : L"";
        const std::wstring parentId = argv && argc == 3 ? argv[2] : L"";
        if (argv) LocalFree(argv);
        if (arguments == L"--address-helper") {
            wchar_t* end{};
            DWORD parent = std::wcstoul(parentId.c_str(), &end, 10);
            return parent && !*end ? serveAddressRequests(parent) : 1;
        }
        ElevatedAddresses addressService;
        const bool direct = isElevated() && arguments != L"--standard-user";
        const bool broker = !direct && arguments != L"--standard-user" && addressService.request();
        AboutActions update;
        return runWindow(instance, show, direct || broker, broker ? &addressService : nullptr, update);
    } catch (const Failure& error) {
        appMessage(nullptr, error.message.c_str(), L"E1682 配置工具", false);
        return 1;
    }
}
