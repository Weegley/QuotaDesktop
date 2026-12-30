#include <winsock2.h>
#include <ws2tcpip.h>
#include <objbase.h>
#include "app_usage.h"
#include <nlohmann/json.hpp>
#include <charconv>
#include <cstring>
#include <fstream>
#include <sstream>
#include <ctime>
#include <cmath>
#include <algorithm>
#include <iterator>
#include <utility>

namespace quota {
using json = nlohmann::json;
namespace {
std::string lowerName(std::string app) {
    auto size = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, app.data(), int(app.size()), nullptr, 0);
    if (!size)
        return {};
    std::wstring wide(size, L'\0');
    MultiByteToWideChar(CP_UTF8, 0, app.data(), int(app.size()), wide.data(), size);
    LCMapStringEx(LOCALE_NAME_INVARIANT, LCMAP_LOWERCASE, wide.data(), size, wide.data(), size, nullptr, nullptr,
                  0);
    app.resize(WideCharToMultiByte(CP_UTF8, 0, wide.data(), size, nullptr, 0, nullptr, nullptr));
    WideCharToMultiByte(CP_UTF8, 0, wide.data(), size, app.data(), int(app.size()), nullptr, nullptr);
    return app;
}
bool validDestinationHost(std::string_view host) {
    if (host.empty() || host.size() > 253 || host.find('.') == host.npos ||
        host.find_first_not_of("abcdefghijklmnopqrstuvwxyz0123456789-.") != host.npos)
        return false;
    while (true) {
        const auto dot = host.find('.');
        const auto part = host.substr(0, dot);
        if (part.empty() || part.size() > 63 || part.front() == '-' || part.back() == '-')
            return false;
        if (dot == host.npos)
            return part.find_first_not_of("0123456789") != part.npos;
        host.remove_prefix(dot + 1);
    }
}
bool parseScopes(std::string_view suffix, Exclusion& rule) {
    while (!suffix.empty()) {
        suffix.remove_prefix(1); // '|'
        const auto next = suffix.find('|');
        auto field = suffix.substr(0, next);
        if (field.starts_with("accounts=") && rule.accounts.empty()) {
            field.remove_prefix(9);
            for (;;) {
                auto comma = field.find(',');
                auto key = field.substr(0, comma);
                if (key.size() != 64 || key.find_first_not_of("0123456789abcdefABCDEF") != key.npos)
                    return false;
                auto& normalized = rule.accounts.emplace_back(key);
                for (char& c : normalized)
                    if (c >= 'A' && c <= 'F')
                        c += 'a' - 'A';
                if (comma == field.npos)
                    break;
                field.remove_prefix(comma + 1);
            }
            std::sort(rule.accounts.begin(), rule.accounts.end());
            if (std::adjacent_find(rule.accounts.begin(), rule.accounts.end()) != rule.accounts.end())
                return false;
        } else if (field.starts_with("network=") && rule.network.empty()) {
            field.remove_prefix(8);
            GUID guid{};
            wchar_t text[39]{};
            if (field.size() != 38 || field.front() != '{' || field.back() != '}' ||
                FAILED(CLSIDFromString(std::wstring(field.begin(), field.end()).c_str(), &guid)) ||
                guid == GUID_NULL || !StringFromGUID2(guid, text, 39))
                return false;
            for (int i = 0; i < 38; ++i)
                rule.network.push_back(static_cast<char>(text[i]));
        } else
            return false;
        if (next == suffix.npos)
            break;
        suffix.remove_prefix(next);
    }
    return true;
}
} // namespace
std::vector<Exclusion> exclusions(const std::string& lines) {
    std::vector<Exclusion> result;
    std::istringstream input(lines);
    std::string line;
    for (int n = 1; std::getline(input, line); ++n) {
        auto invalid = [&] { throw std::invalid_argument(std::to_string(n)); };
        line.erase(0, line.find_first_not_of(" \r\t"));
        line.erase(line.find_last_not_of(" \r\t") + 1);
        if (line.empty())
            continue;
        if (line.size() > 8192 || result.size() >= 128 || line.find('\0') != line.npos)
            invalid();
        Exclusion rule;
        if (auto scope = line.find('|'); scope != line.npos) {
            if (!parseScopes(std::string_view(line).substr(scope), rule))
                invalid();
            line.resize(scope);
        }
        if (line.size() > 1100)
            invalid();
        const auto at = line.rfind('@');
        rule.app = lowerName(line.substr(0, at));
        if (rule.app != "*" && (!rule.app.ends_with(".exe") || rule.app.size() == 4 ||
                                rule.app.find_first_of("*?\\/:<>|\"") != line.npos))
            invalid();
        if (at != line.npos) {
            auto slash = line.find('/', at + 1);
            auto ip = line.substr(at + 1, slash - at - 1);
            rule.family = ip.find(':') == ip.npos ? AF_INET : AF_INET6;
            if (InetPtonA(rule.family, ip.c_str(), rule.address.data()) != 1) {
                rule.host = lowerName(ip);
                if (slash != line.npos || !validDestinationHost(rule.host))
                    invalid();
                rule.family = 0;
                result.push_back(std::move(rule));
                continue;
            }
            rule.bits = rule.family == AF_INET ? 32 : 128;
            if (slash != line.npos) {
                int bits = 0;
                auto end = line.data() + line.size();
                auto res = std::from_chars(line.data() + slash + 1, end, bits);
                if (res.ec != std::errc{} || res.ptr != end || bits < 1 || bits > rule.bits)
                    invalid();
                rule.bits = bits;
            }
        } else if (rule.app == "*")
            invalid();
        result.push_back(rule);
    }
    return result;
}
std::vector<Exclusion> monitoringExclusions(const std::string& lines, bool excludeLocalServiceTraffic) {
    auto rules = exclusions(lines);
    if (excludeLocalServiceTraffic) {
        // Keep built-ins outside the editable rule limit. AppMinute counts a matching flow only once.
        static const auto local =
            exclusions("*@224.0.0.0/4\n*@ff00::/8\n*@255.255.255.255\n*@169.254.0.0/16\n*@fe80::/10");
        rules.insert(rules.end(), local.begin(), local.end());
    }
    return rules;
}
bool Exclusion::applies(const std::string& accountKey, const std::string& networkKey) const {
    if (!network.empty() && _stricmp(network.c_str(), networkKey.c_str()))
        return false;
    return accounts.empty() ||
           std::binary_search(accounts.begin(), accounts.end(), accountKey,
                              [](const auto& a, const auto& b) { return _stricmp(a.c_str(), b.c_str()) < 0; });
}
bool Exclusion::matches(const std::string& name, const std::string& remote) const {
    if (app != "*" && app != name)
        return false;
    if (!host.empty())
        return std::find(resolved.begin(), resolved.end(), remote) != resolved.end();
    if (!family)
        return true;
    std::array<unsigned char, 16> ip{};
    if (InetPtonA(family, remote.c_str(), ip.data()) != 1)
        return false;
    for (int i = 0; i < bits; ++i)
        if ((address[i / 8] ^ ip[i / 8]) & (128 >> (i % 8)))
            return false;
    return true;
}
std::string utcTime(Id utc) {
    std::time_t t = utc;
    std::tm tm{};
    char text[32]{};
    if (gmtime_s(&tm, &t) || !std::strftime(text, sizeof(text), "%Y-%m-%dT%H:%M:%SZ", &tm))
        return {};
    return text;
}
void AppMinute::add(const AppBatch& batch, const std::vector<Exclusion>& rules, const AppTimeline& networks,
                    const SubnetTimeline& subnets) {
    lost += batch.lost;
    buffers += batch.lostBuffers;
    sampled |= batch.running || !batch.flows.empty() || lost || buffers;
    for (auto& flow : batch.flows) {
        if (flow.app == hotspotKey || flow.app == hotspotLocalKey) {
            auto& entry = apps[hotspotKey];
            entry.rx += flow.received;
            entry.tx += flow.sent;
            if (flow.app == hotspotLocalKey)
                entry.excluded += flow.received + flow.sent;
            continue;
        }
        // A colon cannot occur in a Windows executable basename. Only the collector
        // adds this suffix, and executable-wide rules must still apply to every service.
        const bool service = flow.app.starts_with("svchost.exe:");
        auto name = service ? std::string("svchost.exe") : lowerName(flow.app);
        const auto& key = service ? flow.app : name;
        auto& entry = apps[apps.size() >= 512 && !apps.contains(key) ? std::string{} : key];
        entry.rx += flow.received;
        entry.tx += flow.sent;
        const auto& local = flow.secondUtc ? subnets.at(flow.secondUtc, 1) : subnets.at(flow.minuteUtc, 60);
        if (std::any_of(local.ranges.begin(), local.ranges.end(),
                        [&](const auto& range) { return range.matches(name, flow.remote); })) {
            entry.excluded += flow.received + flow.sent;
            continue;
        }
        if (rules.empty())
            continue;
        // A single account minute can contain flows from both sides of a network switch.
        const auto network = flow.secondUtc ? networks.at(flow.secondUtc, 1) : networks.at(flow.minuteUtc, 60);
        if (std::any_of(rules.begin(), rules.end(), [&](const auto& rule) {
                return rule.applies(account.key, network.key) &&
                       (rule.host.empty() || rule.resolvedNetwork == network.key) &&
                       rule.matches(name, flow.remote);
            }))
            entry.excluded += flow.received + flow.sent;
    }
}
template <typename Value> void SampleTimeline<Value>::select(Id utc, Value account) {
    if (lastObservation && utc < *lastObservation)
        changes.clear();
    lastObservation = utc;
    if (changes.empty() || changes.rbegin()->second != account)
        changes[utc] = std::move(account);
    // Retain a predecessor for late batches. Older events remain unassigned.
    while (changes.size() > 1 && std::next(changes.begin())->first < utc - 86400)
        changes.erase(changes.begin());
}
template <typename Value> void SampleTimeline<Value>::observe(Id utc, Value value) {
    // A polled change could have happened at any time since the previous sample.
    // Keep both boundary seconds ambiguous, including two observations in one second.
    if (lastObservation && *lastObservation < utc && !changes.empty() && changes.rbegin()->second != value)
        select(*lastObservation, {});
    select(utc, std::move(value));
}
template <typename Value> const Value& SampleTimeline<Value>::at(Id start, Id span) const {
    // A bucket covering a switch cannot be safely attributed to either side.
    static const Value unknown{};
    auto it = changes.lower_bound(start);
    if (it == changes.begin() || (it != changes.end() && it->first - start < span))
        return unknown;
    return std::prev(it)->second;
}
template class SampleTimeline<AppAccount>;
template class SampleTimeline<LocalSubnets>;
// ETW buffers can arrive late, especially across sleep or a busy UI.
void accumulateApps(AppMinutes& samples, AppBatch batch, const std::vector<Exclusion>& rules, Id now,
                    const AppTimeline& timeline, const AppTimeline& networks, const SubnetTimeline& subnets) {
    std::map<AppMinutes::key_type, AppBatch> split;
    const auto current = now / 60 * 60;
    if (batch.running || batch.lost || batch.lostBuffers) {
        auto& heartbeat = split[{current, timeline.at(now, 1)}];
        heartbeat.running = batch.running;
        heartbeat.lost = batch.lost;
        heartbeat.lostBuffers = batch.lostBuffers;
    }
    for (auto& flow : batch.flows) {
        auto account = flow.secondUtc ? timeline.at(flow.secondUtc, 1) : timeline.at(flow.minuteUtc, 60);
        split[{flow.minuteUtc > 0 ? flow.minuteUtc : current, account}].flows.push_back(std::move(flow));
    }
    for (const auto& [stamp, part] : split) {
        auto& sample = samples[stamp];
        sample.utc = stamp.first;
        sample.account = stamp.second;
        sample.add(part, rules, networks, subnets);
    }
}
void StartupApps::begin(Id utc, const TrafficCheckpoint& saved, const std::string& adapter, const std::string& net) {
    if (!saved.session || saved.accountKey.empty() || adapter.empty() || saved.guid != adapter || net.empty() ||
        utc < saved.utc || utc <= 0)
        return;
    start = last = utc;
    expected = saved.accountKey;
    network = net;
}
bool StartupApps::valid(Id utc, const std::string& net) const {
    return start && net == network && utc >= last && (through || utc - start < 60);
}
bool StartupApps::resolve(AppMinutes& minutes, const AppTimeline& accounts, const AppTimeline& networks,
                          const SubnetTimeline& subnets, Id confirmed, const AppAccount& account,
                          const std::vector<Exclusion>& rules) {
    const bool accepted = waiting() && account.key == expected && confirmed >= last && confirmed - start < 60;
    if (accepted) {
        last = through = confirmed;
        // A dedicated collector was started in this second. No earlier flow qualifies.
        restored.select(start - 1, account);
        earlyRules = rules;
    } else {
        start = through = 0;
        earlyRules.clear();
        restored = {};
    }
    auto batches = std::exchange(pending, {});
    flows = 0;
    for (auto& item : batches)
        process(minutes, std::move(item.batch), item.rules, item.utc, accounts, networks, subnets, item.rules);
    return accepted;
}
void StartupApps::drain(AppMinutes& minutes, AppBatch batch, const std::vector<Exclusion>& rules, Id utc,
                        const AppTimeline& accounts, const AppTimeline& networks, const SubnetTimeline& subnets) {
    if (waiting()) {
        if (utc >= last && utc - start < 60 && !batch.error && !batch.waiting &&
            pending.size() < 60 && batch.flows.size() <= 8192 - flows) {
            last = utc;
            flows += batch.flows.size();
            pending.push_back({std::move(batch), utc, rules});
            return;
        }
        resolve(minutes, accounts, networks, subnets);
    }
    if (through && (utc < last || utc - through > 120))
        resolve(minutes, accounts, networks, subnets);
    last = utc;
    process(minutes, std::move(batch), rules, utc, accounts, networks, subnets, earlyRules);
}
void StartupApps::process(AppMinutes& minutes, AppBatch batch, const std::vector<Exclusion>& rules, Id utc,
                          const AppTimeline& accounts, const AppTimeline& networks, const SubnetTimeline& subnets,
                          const std::vector<Exclusion>& capturedRules) {
    if (through) {
        // ETW can deliver the first seconds after login. Split by capture time, not
        // arrival time. A legacy whole-minute bucket must fit entirely inside the window.
        AppBatch early;
        auto outside = std::partition(batch.flows.begin(), batch.flows.end(), [&](const AppFlow& flow) {
            const Id at = flow.secondUtc ? flow.secondUtc : flow.minuteUtc;
            const Id span = flow.secondUtc ? 1 : 60;
            return at < start || at > through - (span - 1) || !accounts.at(at, span).key.empty();
        });
        early.flows.assign(std::make_move_iterator(outside), std::make_move_iterator(batch.flows.end()));
        batch.flows.erase(outside, batch.flows.end());
        if (utc >= start && utc <= through && accounts.at(utc, 1).key.empty()) {
            early.running = std::exchange(batch.running, false);
            early.lost = std::exchange(batch.lost, 0);
            early.lostBuffers = std::exchange(batch.lostBuffers, 0);
        }
        accumulateApps(minutes, std::move(early), capturedRules, utc, restored, networks, subnets);
    }
    // Heartbeats and ETW loss counters always stay in exactly one batch.
    accumulateApps(minutes, std::move(batch), rules, utc, accounts, networks, subnets);
}
TrafficRow AppMinute::encode(const std::string& adapter) const {
    json row{{"account", account.key}, {"label", account.label}, {"minute", utc}, {"adapter", adapter},
             {"lost", lost}, {"buffers", buffers}, {"apps", json::object()}};
    // Older readers sum everything in apps, so keep this observation outside it.
    auto& list = row["apps"];
    for (const auto& [name, data] : apps) {
        auto& field = name == hotspotKey ? row["hotspot"] : list[name];
        field = {data.rx, data.tx, data.excluded};
    }
    return {utcTime(utc), row.dump()};
}
// Dualog deltas cover the account, including its other devices. A Windows
// counter interval crossing a session boundary belongs only in the PC total.
std::vector<std::pair<TrafficRow, AppAccount>> splitComparison(const TrafficRow& row, const AppAccount& account,
                                                               const AppTimeline& timeline, Id utc,
                                                               bool restartAccountConfirmed) {
    if (row.size() < 22 || row[1] != "Sample")
        return {};
    if (row[19].empty() || account.key.empty() || restartAccountConfirmed)
        return {{row, account}};
    Id seconds = 0;
    const auto& text = row[21];
    auto end = text.data() + text.size();
    auto result = std::from_chars(text.data(), end, seconds);
    if (result.ec == std::errc{} && result.ptr == end && seconds >= 0 && seconds < utc &&
        timeline.at(utc - seconds, seconds + 1) == account)
        return {{row, account}};
    auto local = row;
    local[8].clear();
    if (row[8].empty())
        return {{local, {}}};
    auto server = row;
    server[19].clear();
    return {{local, {}}, {server, account}};
}
TrafficRow appComparison(const TrafficRow& row, const AppAccount& account) {
    // Mirror only actual deltas (traffic_io.cpp CSV schema). Missing samples stay missing.
    if (row.size() < 20 || row[1] != "Sample")
        return {};
    return {row[0], json{{"account", account.key},
                         {"label", account.label},
                         {"sample", row[0]},
                         {"adapterMB", row[19]},
                         {"quotaMB", row[8]}}
                        .dump()};
}
static void readDay(AppReport& out, const std::filesystem::path& dir, int index,
                    const std::optional<std::string>& filter, std::stop_token stop) {
    const auto& range = out.range;
    auto day = range.day + index * 86400;
    auto included = [&](int hour) {
        return hour >= range.first && hour < range.end && (range.selected < 0 || hour == range.selected);
    };
    // Restarts and rule changes can split a UTC minute into several records.
    std::map<std::string, std::map<Id, uint64_t>> peaks;
    auto date = utcTime(day).substr(0, 10);
    auto path = dir / ("app-use-" + date + ".jsonl");
    if (!std::filesystem::exists(path))
        return;
    if (std::filesystem::file_size(path) > 64 * 1024 * 1024)
        throw std::runtime_error("App log too large");
    std::ifstream input(path, std::ios::binary);
    std::string line;
    if (!std::getline(input, line) || line + "\n" != appHeader)
        throw std::runtime_error("App header");
    while (!stop.stop_requested() && std::getline(input, line))
        try {
            auto row = json::parse(line);
            auto key = row.value("account", std::string{});
            out.accounts[key] = row.value("label", std::string{});
            if (filter && key != *filter)
                continue;
            if (row.contains("sample")) {
                auto stamp = row.at("sample").get<std::string>();
                int hour = 0;
                if (stamp.size() < 14 || stamp.substr(0, 10) != date || stamp[10] != 'T' || stamp[13] != ':' ||
                    std::from_chars(stamp.data() + 11, stamp.data() + 13, hour).ptr != stamp.data() + 13 ||
                    hour < 0 || hour >= 24)
                    throw std::runtime_error("Sample date");
                if (!included(hour))
                    continue;
                auto add = [&](const char* field, double& total, bool& known) {
                    auto text = row.at(field).get<std::string>();
                    if (text.empty())
                        return;
                    double amount = 0;
                    auto end = text.data() + text.size();
                    auto r = std::from_chars(text.data(), end, amount);
                    if (r.ec != std::errc{} || r.ptr != end || !std::isfinite(amount) || amount < 0)
                        throw std::runtime_error("Delta");
                    total += amount;
                    known = true;
                };
                add("adapterMB", out.adapterMB, out.adapterKnown);
                add("quotaMB", out.quotaMB, out.quotaKnown);
                continue;
            }
            auto utc = row.at("minute").get<Id>();
            if (utc < 0 || utcTime(utc).substr(0, 10) != date)
                throw std::runtime_error("Date");
            const int hour = int(utc / 3600 % 24);
            if (hour < range.first || hour >= range.end)
                continue;
            const int slot = range.days ? index : hour - range.first;
            out.known[slot] = true;
            if (included(hour))
                out.incomplete |= row.at("lost") != 0 || row.at("buffers") != 0;
            auto& entries = row.at("apps");
            if (row.contains("hotspot")) {
                if (entries.contains(hotspotKey))
                    out.incomplete = true;
                entries[hotspotKey] = std::move(row.at("hotspot"));
            }
            for (auto& [name, v] : entries.items()) {
                if (!v.is_array() || v.size() != 3 || !v[0].is_number_unsigned() || !v[1].is_number_unsigned() ||
                    !v[2].is_number_unsigned())
                    throw std::runtime_error("Bytes");
                AppBytes delta{v[0].get<uint64_t>(), v[1].get<uint64_t>(), v[2].get<uint64_t>()};
                if (delta.rx > UINT64_MAX - delta.tx || delta.excluded > delta.rx + delta.tx)
                    throw std::runtime_error("Total");
                // The private side can also contain local application traffic.
                // Never add a second observation to the application chart or totals.
                if (name != hotspotKey)
                    out.bars[slot] += delta.counted();
                if (!included(hour))
                    continue;
                if (name == hotspotKey && !out.hotspot)
                    out.hotspot.emplace();
                auto& a = name == hotspotKey ? *out.hotspot : out.totals[name];
                a.rx += delta.rx;
                a.tx += delta.tx;
                a.excluded += delta.excluded;
                auto& minute = peaks[name][utc / 60];
                minute += delta.counted();
                if (minute > a.peak) {
                    a.peak = minute;
                    a.peakUtc = utc / 60 * 60;
                }
            }
        } catch (const std::exception&) {
            out.incomplete = true;
        }
    if (input.bad())
        out.incomplete = true;
}
AppReport readApps(const std::filesystem::path& dir, AppRange range, std::optional<std::string> filter,
                   std::stop_token stop) {
    if (range.day < 0 || range.day % 86400 || range.day > INT64_MAX - 31 * 86400 || range.days < 0 ||
        range.days > 31 || range.first < 0 || range.end > 24 || range.first >= range.end ||
        (range.selected != -1 && (range.selected < range.first || range.selected >= range.end)) ||
        (range.days && (range.first || range.end != 24 || range.selected != -1)))
        throw std::invalid_argument("App range");
    AppReport out;
    out.range = range;
    for (int i = 0; i < std::max(1, range.days) && !stop.stop_requested(); ++i) {
        try {
            readDay(out, dir, i, filter, stop);
        } catch (const std::exception&) {
            out.incomplete = true;
        }
    }
    return out;
}
} // namespace quota
