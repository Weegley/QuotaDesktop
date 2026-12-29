#pragma once
#include <functional>
#include <string>
#include <utility>

namespace quota {
// Canonical interface GUID, Windows Network List ID and the exact WCM profile.
// cost and source are the original WCM_CONNECTION_COST_DATA values.
struct MeteredState {
    std::string adapter, network, profile;
    unsigned long cost = 0, source = 0;
    bool operator==(const MeteredState&) const = default;
};

bool isMetered(const MeteredState& state);
bool sameMeteredNetwork(const MeteredState& a, const MeteredState& b);

// Return a Win32 error, or zero on success. Save the first successful snapshot
// before enabling. Pass that same snapshot with enable=false to restore.
unsigned long queryMetered(const std::string& adapter, MeteredState& state);
unsigned long setMetered(const MeteredState& original, bool enable, std::string* trace = nullptr);

namespace metered_detail {
using Read = std::function<unsigned long(const std::string&, MeteredState&)>;
using Write = std::function<unsigned long(const MeteredState&)>;
unsigned long update(const MeteredState& original, bool enable, const Read& read, const Write& write,
                     const Write& fallback = {});
std::pair<unsigned long, unsigned long> ethernetCost(const MeteredState& target, unsigned long currentSource,
                                                     bool retry);
std::wstring wifiCostArguments(const MeteredState& target, const std::wstring& alias);
} // namespace metered_detail
} // namespace quota
