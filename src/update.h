#pragma once

#include <cstdint>
#include <optional>
#include <functional>
#include <string>
#include <string_view>
#include <vector>

namespace quota {

inline constexpr std::string_view updateRepository = "Weegley/QuotaDesktop";

bool IsNewerVersion(std::string_view candidate, std::string_view installed);
std::string LocalizedChangelog(std::string_view text, bool russian);

struct UpdateInfo {
    std::string version;
    std::string notes;
    std::string title;
    std::string assetUrl;
    std::string sha256;
    std::uint64_t size{};
    std::string repository;
};

std::optional<UpdateInfo> CheckForUpdate(std::string_view currentVersion,
                                         std::string_view repository = updateRepository, bool russian = false);

// Prepare in background. Invoke returned function only when session work is idle,
// then exit normally. Dropping it instead cancels and removes the staged files.
using DownloadProgress = std::function<void(std::uint64_t received)>;
std::function<void()> PrepareUpdate(const UpdateInfo& update, const DownloadProgress& progress = {});

// Call before opening the main window or starting any network activity.
// A value is the exit code of an internal update operation.
std::optional<int> RunUpdateMode(const std::vector<std::wstring>& argv);

// No network, system settings or running installations are involved.
void RunUpdateSelfTests();

} // namespace quota
