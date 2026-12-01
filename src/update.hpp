#pragma once
#include <string>
#include <string_view>

namespace e1682 {
inline constexpr wchar_t repositoryUrl[] = L"https://github.com/llbk-kevin/ZONRI_E1682_Config";
enum class UpdateState { current, ahead, newer, failed };
struct UpdateResult {
    UpdateState state{UpdateState::failed};
    std::wstring tag;
};
UpdateResult compareRelease(std::string_view localVersion, std::string_view response);
UpdateResult checkUpdate();
}
