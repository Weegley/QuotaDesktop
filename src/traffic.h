#pragma once
#include "core.h"
#include <map>
#include <optional>
#include <set>

namespace quota {
using Whitelist = std::map<std::string, std::string>;
using TrafficRow = std::vector<std::string>;
struct TrafficCounters {
    std::string name, guid, note;
    std::uint64_t received = 0, sent = 0;
    bool valid = false;
    Id addressCreated = 0;
};
// A zero session disables adapter recovery without invalidating the account quota.
struct TrafficCheckpoint {
    std::string accountKey, ip, guid, resetUtc, period;
    Id session, carrier, addressCreated, utc, elapsed, quotaElapsed, sleepMs;
    std::uint64_t received, sent, lastReceived, lastSent, pendingBytes;
    double used, lastUsed, limit;
    std::string sourceDay{}; // Validated CSV day for a pending restart, outside the serialized sample.
};
struct TrafficInput {
    std::string key, account, ip;
    Id utc = 0, elapsed = 0; // UTC epoch seconds, monotonic seconds
    bool logging = false, notify = false, discontinuity = false;
    bool freshQuota = false, freshDevices = false, poll = false;
    const Snapshot& snap;
    const Whitelist& whitelist;
    TrafficCounters counters;
    bool fallback = false;
    std::map<Id, std::string> computerNames;
    std::string accountKey;
    Id sleepMs = -1;
    bool resumed = false; // Check the live adapter before the next scheduled sample.
    std::map<std::string, std::string> macs;
    bool comparisonActive = false; // Application monitoring is tracking this account and adapter.
};
// Static reason codes only. A null reason means the corresponding checks passed.
struct CheckpointDecision {
    const char* quotaError = nullptr;
    const char* adapterError = nullptr;
};
struct TrafficOutput {
    CheckpointDecision restoration;
    std::vector<TrafficRow> rows;
    std::vector<Device> alerts;
    bool restartAccountConfirmed = false;
};
class TrafficMonitor {
public:
    TrafficOutput update(const TrafficInput& input, const TrafficCheckpoint* resume = nullptr);
    std::optional<TrafficCheckpoint> checkpoint(CheckpointDecision* decision = nullptr) const;
    bool needsSample(Id elapsed) const;
    TrafficRow nameResolved(Id utc, const std::string& ip, const std::string& name) const;

private:
    struct Sample {
        TrafficCounters counters;
        std::string ip, accountKey;
        Id session, utc, sleepMs;
        std::uint64_t lastReceived = counters.received, lastSent = counters.sent;
        bool interrupted = false, restartAnchor = false;
    };
    struct QuotaSample {
        Id elapsed, carrier;
        std::string accountKey, resetUtc, period;
        double used, limit, lastUsed = used;
        bool reset = false;
        std::optional<std::uint64_t> localBytes = 0;
    };
    std::optional<Sample> previous;
    std::optional<QuotaSample> previousQuota;
    Id sampledAt = 0, carrier = 0;
    bool logging = false, notifyReady = false;
    std::string key, account, verifiedKey;
    std::optional<std::set<std::string>> devices;
    std::map<std::string, std::string> lastMacs;
};
} // namespace quota
