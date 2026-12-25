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
};
struct TrafficOutput {
    std::vector<TrafficRow> rows;
    std::vector<Device> alerts;
};
class TrafficMonitor {
public:
    TrafficOutput update(const TrafficInput& input);
    bool needsSample(Id elapsed) const;
    TrafficRow nameResolved(Id utc, const std::string& ip, const std::string& name) const;

private:
    struct Sample {
        TrafficCounters counters;
        std::string ip, resetUtc, period;
        double used = -1, limit = -1;
        std::uint64_t lastReceived = counters.received, lastSent = counters.sent;
        double lastUsed = used;
        bool interrupted = false, quotaReset = false;
    };
    std::optional<Sample> previous;
    Id sampledAt = 0, carrier = 0;
    bool logging = false, notifyReady = false;
    std::string key, account;
    std::optional<std::set<std::string>> devices;
};
} // namespace quota
