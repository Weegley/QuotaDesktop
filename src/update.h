#pragma once

#include <cstdint>
#include <exception>
#include <optional>
#include <functional>
#include <string>
#include <string_view>
#include <vector>

namespace quota {

inline constexpr std::string_view updateRepository = "Weegley/QuotaDesktop";

// Runs at the GUI's own privilege level. An elevated collector must never
// launch a user-writable client executable with its elevated rights.
class ClientWatch {
    void* child = nullptr;
    void* cancel = nullptr;
    std::uint64_t nextStart = 0;
public:
    ClientWatch() = default;
    ClientWatch(const ClientWatch&) = delete;
    ClientWatch& operator=(const ClientWatch&) = delete;
    ~ClientWatch() { stop(); }
    void defer(std::uint64_t until) { nextStart = until; }
    bool ensure(std::uint64_t tick) noexcept;
    void stop() noexcept;
};
int WatchClient(const std::vector<std::wstring>& args) noexcept;

std::string Sha256(std::string_view data);
bool IsNewerVersion(std::string_view candidate, std::string_view installed);

struct UpdateInfo {
    std::string version;
    std::string notes;
    std::string title;
    std::string assetUrl;
    std::string sha256;
    std::uint64_t size{};
    std::string repository;
};

struct PartialUpdate {
    std::string sha256;
    std::string bytes;
};

using UpdateRetry = std::function<void(std::string_view reason)>;
std::string UpdateErrorMessage(const std::exception& error, bool russian);
std::optional<UpdateInfo> CheckForUpdate(std::string_view currentVersion,
                                         std::string_view repository = updateRepository, bool russian = false,
                                         const UpdateRetry& retry = {});

// Prepare in background. Invoke returned function only when session work is idle,
// then exit normally. Dropping it instead cancels and removes the staged files.
using DownloadProgress = std::function<void(std::uint64_t received)>;
std::function<void()> PrepareUpdate(const UpdateInfo& update, const DownloadProgress& progress = {},
                                    const UpdateRetry& retry = {}, PartialUpdate* partial = nullptr);

// Call before opening the main window or starting any network activity.
// A value is the exit code of an internal update operation.
std::optional<int> RunUpdateMode(const std::vector<std::wstring>& argv);

// No network, system settings or running installations are involved.
void RunUpdateSelfTests();

} // namespace quota
