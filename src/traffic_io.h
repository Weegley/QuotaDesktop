#pragma once
#include "traffic.h"
#include <atomic>
#include <condition_variable>
#include <deque>
#include <filesystem>
#include <mutex>
#include <thread>

namespace quota {
// The source address and optional GUID must refer to the same server connection.
TrafficCounters sampleTraffic(const std::string& localIp, const std::string& adapter);

class TrafficWriter {
public:
    explicit TrafficWriter(std::filesystem::path directory);
    ~TrafficWriter();
    void enqueue(TrafficRow row);
    bool takeError() { return failed.exchange(false); }

private:
    void run();
    std::filesystem::path directory;
    std::mutex mutex;
    std::condition_variable wake;
    std::deque<TrafficRow> pending;
    std::atomic_bool failed = false;
    bool stopping = false;
    std::thread worker;
};

// Explicit application data reset only. Drain the writer before calling.
void clearTrafficLogs(const std::filesystem::path& directory);
} // namespace quota
