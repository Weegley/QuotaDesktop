#pragma once
#include "traffic.h"
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <deque>
#include <filesystem>
#include <mutex>
#include <thread>

namespace quota {
// The source address and optional GUID must refer to the same server connection.
TrafficCounters sampleTraffic(const std::string& localIp, const std::string& adapter);

inline constexpr std::string_view appHeader = "{\"format\":\"QuotaDesktop.Apps.1\"}\n";
class TrafficWriter {
public:
    explicit TrafficWriter(std::filesystem::path directory, bool applications = false);
    ~TrafficWriter();
    void enqueue(TrafficRow row);
    // Drain the queue and persist a continuation only after all CSV writes succeeded.
    // Optional diagnostics are static codes, including when an exception escapes.
    void finish(const std::optional<TrafficCheckpoint>& checkpoint = {}, const char** reason = nullptr);
    bool takeError() { return failed.exchange(false); }

    bool retrying() const { return blocked.load(); }

private:
    void fail(const char* reason);
    bool append(const std::filesystem::path& file, const std::string& line);
    void run();
    std::filesystem::path directory;
    bool applications;
    std::mutex mutex;
    std::condition_variable wake;
    std::deque<TrafficRow> pending;
    std::atomic_bool failed = false;
    std::atomic<const char*> firstFailure = nullptr;
    std::atomic_bool blocked = false;
    bool stopping = false;
    std::chrono::steady_clock::time_point stopDeadline{};
    std::filesystem::path lastSampleFile;
    std::thread worker;
};

// Consumes the checkpoint before starting a new log. Never reuse it after a crash.
std::optional<TrafficCheckpoint> takeTrafficCheckpoint(const std::filesystem::path& directory,
                                                       const char** reason = nullptr);

// Explicit application data reset only. Drain the writer before calling.
void clearTrafficLogs(const std::filesystem::path& directory);
} // namespace quota
