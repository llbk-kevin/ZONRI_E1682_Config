#include "update.hpp"
#include "version.h"
#include <windows.h>
#include <winhttp.h>
#include <array>
#include <charconv>
#include <memory>
#include <optional>

namespace e1682 {
namespace {
using Version = std::array<unsigned, 3>;
std::optional<Version> version(std::string_view text) {
    if (text.starts_with('v')) text.remove_prefix(1);
    Version out{};
    for (unsigned i = 0; i < out.size(); ++i) {
        const char* start = text.data();
        const auto end = start + text.size();
        auto [next, error] = std::from_chars(start, end, out[i]);
        if (error != std::errc{} || (next - start > 1 && *start == '0')) return {};
        if (i + 1 == out.size()) return next == end ? std::optional{out} : std::nullopt;
        if (next == end || *next != '.') return {};
        text.remove_prefix(static_cast<size_t>(next + 1 - start));
    }
    return {};
}
// Read the top-level tag. Release descriptions and nested assets can contain arbitrary quoted text.
std::string_view releaseTag(std::string_view json) {
    auto at = json.find_first_not_of(" \r\n\t");
    if (at == json.npos || json[at] != '{') return {};
    unsigned depth = 0;
    bool tagValue = false;
    for (; at < json.size(); ++at) {
        const char c = json[at];
        if (c == '{' || c == '[') ++depth;
        if (c == '}' || c == ']') {
            if (!depth || !--depth) break;
        }
        if (c != '"') continue;
        const auto begin = ++at;
        while (at < json.size() && json[at] != '"') {
            if (json[at] == '\\') ++at;
            ++at;
        }
        if (at >= json.size()) break;
        auto token = json.substr(begin, at - begin);
        if (tagValue) return token;
        if (depth == 1 && token == "tag_name") {
            const auto colon = json.find_first_not_of(" \r\n\t", at + 1);
            if (colon == json.npos || json[colon] != ':') continue;
            const auto val = json.find_first_not_of(" \r\n\t", colon + 1);
            if (val == json.npos || json[val] != '"') return {};
            tagValue = true;
            at = val - 1;
        }
    }
    return {};
}
struct Close { void operator()(void* p) const { WinHttpCloseHandle(p); } };
using Http = std::unique_ptr<void, Close>;
}
UpdateResult compareRelease(std::string_view local, std::string_view response) {
    const auto tag = releaseTag(response);
    if (tag.empty()) return {};
    const auto a = version(local), b = version(tag);
    if (!a || !b) return {};
    return {*a < *b ? UpdateState::newer : *a == *b ? UpdateState::current : UpdateState::ahead,
            std::wstring(tag.begin(), tag.end())};
}
UpdateResult checkUpdate() {
    Http session(WinHttpOpen(L"E1682Config/" E1682_VERSION_W, WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY,
                             WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0));
    if (!session || !WinHttpSetTimeouts(session.get(), 4000, 4000, 4000, 5000)) return {};
    Http host(WinHttpConnect(session.get(), L"api.github.com", INTERNET_DEFAULT_HTTPS_PORT, 0));
    if (!host) return {};
    Http request(WinHttpOpenRequest(host.get(), L"GET", L"/repos/llbk-kevin/ZONRI_E1682_Config/releases/latest",
                                    nullptr, WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES, WINHTTP_FLAG_SECURE));
    if (!request) return {};
    DWORD redirect = WINHTTP_OPTION_REDIRECT_POLICY_NEVER;
    if (!WinHttpSetOption(request.get(), WINHTTP_OPTION_REDIRECT_POLICY, &redirect, sizeof(redirect)) ||
        !WinHttpSendRequest(request.get(), L"Accept: application/vnd.github+json\r\n", static_cast<DWORD>(-1),
                            nullptr, 0, 0, 0) || !WinHttpReceiveResponse(request.get(), nullptr)) return {};
    DWORD status{}, length = sizeof(status);
    if (!WinHttpQueryHeaders(request.get(), WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
        WINHTTP_HEADER_NAME_BY_INDEX, &status, &length, WINHTTP_NO_HEADER_INDEX) || status != 200) return {};
    std::string body;
    char buffer[8192];
    DWORD received{};
    while (WinHttpReadData(request.get(), buffer, sizeof(buffer), &received)) {
        if (!received) return compareRelease(E1682_VERSION, body);
        if (body.size() + received > 1024 * 1024) break;
        body.append(buffer, received);
    }
    return {};
}
}
