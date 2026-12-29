#pragma once
#include "app_trace.h"
#include "traffic_io.h"
#include <array>
#include <optional>
#include <stop_token>
namespace quota {
struct Exclusion {
    std::string app, host;
    std::vector<std::string> accounts; // Empty means all accounts, including unassigned traffic.
    std::string network;               // Empty means all networks.
    std::vector<std::string> resolved; // Runtime DNS answers for the monitored adapter only.
    std::string resolvedNetwork;
    std::array<unsigned char, 16> address{};
    int family = 0, bits = 0;
    bool operator==(const Exclusion&) const = default;
    bool applies(const std::string& accountKey, const std::string& networkKey) const;
    bool matches(const std::string& name, const std::string& remote) const;
};
std::vector<Exclusion> exclusions(const std::string& lines);
std::vector<Exclusion> monitoringExclusions(const std::string& lines, bool excludeLocalServiceTraffic);
struct AppBytes {
    uint64_t rx = 0, tx = 0, excluded = 0, peak = 0;
    Id peakUtc = 0;
    uint64_t counted() const { return rx + tx - excluded; }
};
struct AppAccount {
    std::string key, label;
    auto operator<=>(const AppAccount&) const = default;
};
template <typename Value> class SampleTimeline {
    std::map<Id, Value> changes;
    std::optional<Id> lastObservation;

public:
    void select(Id utc, Value value);
    void observe(Id utc, Value value);
    const Value& at(Id start, Id span) const;
};
using AppTimeline = SampleTimeline<AppAccount>;
struct LocalSubnets {
    std::string network;
    std::vector<Exclusion> ranges;
    bool operator==(const LocalSubnets&) const = default;
};
using SubnetTimeline = SampleTimeline<LocalSubnets>;
struct AppMinute {
    AppAccount account;
    std::map<std::string, AppBytes> apps;
    uint64_t lost = 0, buffers = 0;
    Id utc = 0;
    bool sampled = false;
    void add(const AppBatch&, const std::vector<Exclusion>&, const AppTimeline& networks = {},
             const SubnetTimeline& subnets = {});
    TrafficRow encode(const std::string& adapter) const;
};
using AppMinutes = std::map<std::pair<Id, AppAccount>, AppMinute>;
void accumulateApps(AppMinutes& samples, AppBatch batch, const std::vector<Exclusion>& rules, Id now,
                    const AppTimeline& timeline = {}, const AppTimeline& networks = {},
                    const SubnetTimeline& subnets = {});
struct AppRange {
    Id day = 0;              // UTC midnight
    int days = 0;            // zero for hourly bars
    int first = 0, end = 24; // UTC hours, exclusive end
    int selected = -1;       // detail for a single hour while keeping the graph
    int count() const { return days ? days : end - first; }
};
struct AppReport {
    AppRange range;
    std::map<std::string, std::string> accounts;
    std::array<uint64_t, 31> bars{};
    std::array<bool, 31> known{};
    std::map<std::string, AppBytes> totals;
    double adapterMB = 0, quotaMB = 0;
    bool incomplete = false, adapterKnown = false, quotaKnown = false;
};
std::string utcTime(Id utc);
std::vector<std::pair<TrafficRow, AppAccount>> splitComparison(const TrafficRow& row, const AppAccount& account,
                                                               const AppTimeline& timeline, Id utc,
                                                               bool restartAccountConfirmed = false);
TrafficRow appComparison(const TrafficRow& sample, const AppAccount& account = {});
AppReport readApps(const std::filesystem::path& dir, AppRange range, std::optional<std::string> filter = {},
                   std::stop_token stop = {});
} // namespace quota
