#pragma once
#include "app_usage.h"

namespace quota {
struct AppImage {
    std::wstring path, title, company, version;
};
using AppImages = std::map<std::string, std::vector<AppImage>>;

// Current processes only. Never interpret history keys as filesystem paths.
AppImages runningImages(const AppReport& report, std::stop_token stop = {});
bool revealImage(const std::wstring& path);
} // namespace quota
