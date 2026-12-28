#include <winsock2.h>
#include <ws2tcpip.h>
#include "app_usage.h"
#include <nlohmann/json.hpp>
#include <charconv>
#include <fstream>
#include <sstream>
#include <ctime>
#include <cmath>
#include <algorithm>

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
        if (line.size() > 1100 || result.size() >= 128 || line.find('\0') != line.npos)
            invalid();
        const auto at = line.rfind('@');
        Exclusion rule;
        rule.app = lowerName(line.substr(0, at));
        if (rule.app != "*" && (!rule.app.ends_with(".exe") || rule.app.size() == 4 ||
                                rule.app.find_first_of("*?\\/:<>|\"") != line.npos))
            invalid();
        if (at != line.npos) {
            auto slash = line.find('/', at + 1);
            auto ip = line.substr(at + 1, slash - at - 1);
            rule.family = ip.find(':') == ip.npos ? AF_INET : AF_INET6;
            if (InetPtonA(rule.family, ip.c_str(), rule.address.data()) != 1)
                invalid();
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
bool Exclusion::matches(const std::string& name, const std::string& remote) const {
    if (app != "*" && app != name)
        return false;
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
void AppMinute::add(const AppBatch& batch, const std::vector<Exclusion>& rules) {
    lost += batch.lost;
    buffers += batch.lostBuffers;
    sampled |= batch.running || !batch.flows.empty() || lost || buffers;
    for (auto& flow : batch.flows) {
        auto name = lowerName(flow.app);
        auto& entry = apps[apps.size() >= 512 && !apps.contains(name) ? std::string{} : name];
        entry.rx += flow.received;
        entry.tx += flow.sent;
        if (std::any_of(rules.begin(), rules.end(), [&](auto& rule) { return rule.matches(name, flow.remote); }))
            entry.excluded += flow.received + flow.sent;
    }
}
// ETW buffers can arrive late, especially across sleep or a busy UI.
void accumulateApps(AppMinutes& samples, AppBatch batch, const std::vector<Exclusion>& rules, Id now) {
    std::map<Id, AppBatch> split;
    const auto current = now / 60 * 60;
    if (batch.running || batch.lost || batch.lostBuffers) {
        auto& heartbeat = split[current];
        heartbeat.running = batch.running;
        heartbeat.lost = batch.lost;
        heartbeat.lostBuffers = batch.lostBuffers;
    }
    for (auto& flow : batch.flows)
        split[flow.minuteUtc > 0 ? flow.minuteUtc : current].flows.push_back(std::move(flow));
    for (const auto& [stamp, part] : split) {
        auto& sample = samples[stamp];
        sample.utc = stamp;
        sample.add(part, rules);
    }
}
TrafficRow AppMinute::encode(const std::string& adapter) const {
    json list = json::object();
    for (auto& [name, data] : apps)
        list[name] = {data.rx, data.tx, data.excluded};
    return {
        utcTime(utc),
        json{{"minute", utc}, {"adapter", adapter}, {"lost", lost}, {"buffers", buffers}, {"apps", list}}.dump()};
}
TrafficRow appComparison(const TrafficRow& row) {
    // Mirror only actual deltas (traffic_io.cpp CSV schema). Missing samples stay missing.
    if (row.size() < 20 || row[1] != "Sample")
        return {};
    return {row[0], json{{"sample", row[0]}, {"adapterMB", row[19]}, {"quotaMB", row[8]}}.dump()};
}
AppDay readApps(const std::filesystem::path& dir, Id day, int hour) {
    AppDay out;
    // Restarts and rule changes can split a UTC minute into several records.
    std::map<std::string, std::map<Id, uint64_t>> peaks;
    auto date = utcTime(day).substr(0, 10);
    auto path = dir / ("app-use-" + date + ".jsonl");
    if (!std::filesystem::exists(path))
        return out;
    if (std::filesystem::file_size(path) > 64 * 1024 * 1024)
        throw std::runtime_error("App log too large");
    std::ifstream input(path, std::ios::binary);
    std::string line;
    if (!std::getline(input, line) || line + "\n" != appHeader)
        throw std::runtime_error("App header");
    while (std::getline(input, line))
        try {
            auto row = json::parse(line);
            if (row.contains("sample")) {
                auto stamp = row.at("sample").get<std::string>();
                if (hour >= 0 && std::stoi(stamp.substr(11, 2)) != hour)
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
            int slot = int(utc / 3600 % 24);
            out.known[slot] = true;
            out.incomplete |= row.at("lost") != 0 || row.at("buffers") != 0;
            for (auto& [name, v] : row.at("apps").items()) {
                if (!v.is_array() || v.size() != 3 || !v[0].is_number_unsigned() || !v[1].is_number_unsigned() ||
                    !v[2].is_number_unsigned())
                    throw std::runtime_error("Bytes");
                AppBytes delta{v[0].get<uint64_t>(), v[1].get<uint64_t>(), v[2].get<uint64_t>()};
                if (delta.rx > UINT64_MAX - delta.tx || delta.excluded > delta.rx + delta.tx)
                    throw std::runtime_error("Total");
                out.hourly[slot] += delta.counted();
                if (hour >= 0 && slot != hour)
                    continue;
                auto& a = out.totals[name];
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
    return out;
}
} // namespace quota
