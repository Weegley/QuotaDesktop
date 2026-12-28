#pragma once
#include "app_trace.h"
#include "traffic_io.h"
#include <array>
namespace quota {
struct Exclusion {
    std::string app;
    std::array<unsigned char, 16> address{};
    int family = 0, bits = 0;
    bool matches(const std::string& name, const std::string& remote) const;
};
std::vector<Exclusion> exclusions(const std::string& lines);
struct AppBytes {
    uint64_t rx = 0, tx = 0, excluded = 0, peak = 0;
    Id peakUtc = 0;
    uint64_t counted() const { return rx + tx - excluded; }
};
struct AppMinute {
    std::map<std::string, AppBytes> apps;
    uint64_t lost = 0, buffers = 0;
    Id utc = 0;
    bool sampled = false;
    void add(const AppBatch&, const std::vector<Exclusion>&);
    TrafficRow encode(const std::string& adapter) const;
};
using AppMinutes = std::map<Id, AppMinute>;
void accumulateApps(AppMinutes& samples, AppBatch batch, const std::vector<Exclusion>& rules, Id now);
struct AppDay {
    std::array<uint64_t, 24> hourly{};
    std::array<bool, 24> known{};
    std::map<std::string, AppBytes> totals;
    double adapterMB = 0, quotaMB = 0;
    bool incomplete = false, adapterKnown = false, quotaKnown = false;
};
std::string utcTime(Id utc);
TrafficRow appComparison(const TrafficRow& sample);
AppDay readApps(const std::filesystem::path& dir, Id day, int hour = -1);
} // namespace quota
