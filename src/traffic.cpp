#include "traffic.h"
#include <algorithm>
#include <charconv>
#include <cmath>
#include <ctime>
#include <limits>
#include <utility>

namespace quota {
namespace {
// Keep the wire order in sync with the CSV header.
enum Column {
    TimestampUTC,
    Event,
    Account,
    CarrierName,
    Connected,
    QuotaLimitMB,
    QuotaUsedMB,
    QuotaRemainingMB,
    QuotaDeltaMB,
    QuotaUpdatedUTC,
    QuotaValid,
    AdapterName,
    AdapterGuid,
    LocalIP,
    ReceivedBytes,
    SentBytes,
    ReceivedDeltaBytes,
    SentDeltaBytes,
    TotalDeltaBytes,
    TotalDeltaMB,
    DifferenceMB,
    IntervalSeconds,
    DeviceCount,
    DeviceLimit,
    DeviceIPs,
    DeviceSessions,
    AddedDevices,
    RemovedDevices,
    DevicesValid,
    Notes,
    WhitelistedDevices,
    UnknownDevices,
    LocalDeviceIP,
    DeviceNetBIOS,
    DeviceMAC,
    Columns
};
std::string timestamp(Id seconds) {
    const std::time_t t = seconds;
    std::tm parts{};
    char buffer[32]{};
    if (gmtime_s(&parts, &t) || !std::strftime(buffer, sizeof(buffer), "%Y-%m-%dT%H:%M:%SZ", &parts))
        return {};
    return buffer;
}
std::string mb(double value) {
    // One byte is 0.000001 decimal MB. Do not round before subtracting.
    char buffer[336];
    auto [end, error] = std::to_chars(buffer, buffer + sizeof(buffer), value, std::chars_format::fixed, 6);
    if (error != std::errc{})
        return {};
    while (end[-1] == '0')
        --end;
    if (end[-1] == '.')
        --end;
    return std::string(buffer, end);
}
void append(std::string& list, const std::string& value) {
    if (!list.empty())
        list += ", ";
    list += value;
}
} // namespace

// A reply may arrive between polls and the device may be gone by the next one.
TrafficRow TrafficMonitor::nameResolved(Id utc, const std::string& ip, const std::string& name) const {
    TrafficRow row(Columns);
    row[TimestampUTC] = timestamp(utc);
    row[Account] = account;
    row[Event] = "NameResolved";
    row[DeviceNetBIOS] = ip + "=" + name;
    row[DevicesValid] = row[QuotaValid] = "0";
    return row;
}

bool TrafficMonitor::needsSample(Id elapsed) const {
    return logging && elapsed - sampledAt >= 60;
}

std::optional<TrafficCheckpoint> TrafficMonitor::checkpoint(CheckpointDecision* decision) const {
    const auto quotaError = [&]() -> const char* {
        if (!logging)
            return "logging_disabled";
        if (!previous)
            return "no_sample";
        if (!previousQuota)
            return "no_verified_quota";
        if (previousQuota->reset)
            return "quota_reset";
        if (previousQuota->accountKey.empty())
            return "account_unverified";
        if (!previousQuota->carrier)
            return "carrier_unverified";
        if (!validUtc(previousQuota->resetUtc))
            return "invalid_reset_time";
        return nullptr;
    }();
    if (decision)
        *decision = {quotaError, quotaError ? "no_quota_baseline" : nullptr};
    if (quotaError)
        return {};
    const auto& p = *previous;
    const auto& c = p.counters;
    const auto& q = *previousQuota;
    const auto adapterError = [&]() -> const char* {
        if (p.interrupted)
            return "network_discontinuity";
        if (!q.localBytes)
            return "incomplete_interval";
        if (!c.valid)
            return "counters_unavailable";
        if (c.guid.empty())
            return "adapter_unknown";
        if (!c.addressCreated)
            return "address_lifetime_unknown";
        if (q.accountKey != p.accountKey)
            return "account_changed";
        if (p.ip.empty())
            return "ip_unknown";
        if (p.sleepMs < 0)
            return "sleep_clock_unavailable";
        if (!p.session)
            return "session_unverified";
        return nullptr;
    }();
    if (decision)
        decision->adapterError = adapterError;
    return TrafficCheckpoint{q.accountKey, p.ip, c.guid, q.resetUtc, q.period, adapterError ? 0 : p.session, q.carrier,
                             c.addressCreated, p.utc, sampledAt, q.elapsed, p.sleepMs, c.received, c.sent,
                             p.lastReceived, p.lastSent, q.localBytes.value_or(0), q.used, q.lastUsed, q.limit};
}

static const char* quotaRejection(const TrafficCheckpoint& p, const TrafficInput& in) {
    const auto& s = in.snap;
    if (p.accountKey.empty() || p.accountKey != in.accountKey)
        return "account_changed";
    if (!s.trusted)
        return "untrusted_server";
    if (!s.reachable)
        return "server_unreachable";
    if (!s.authenticated)
        return "not_authenticated";
    if (!s.carrierRead || !p.carrier)
        return "carrier_unverified";
    if (p.carrier != s.carrierId)
        return "carrier_changed";
    if (!validUtc(p.resetUtc))
        return "invalid_reset_time";
    if (p.resetUtc != s.resetUtc)
        return "reset_time_changed";
    if (p.period != s.period)
        return "period_changed";
    if (p.limit != s.limit)
        return "limit_changed";
    if (!(p.used >= 0 && p.lastUsed >= p.used))
        return "invalid_saved_usage";
    if (!(s.used >= p.lastUsed))
        return "usage_decreased";
    return nullptr;
}

static const char* adapterRejection(const TrafficCheckpoint& p, const TrafficInput& in, const std::string& ip) {
    const auto& s = in.snap;
    const auto& c = in.counters;
    if (in.resumed)
        return "wake_detected";
    if (p.elapsed < 0 || p.quotaElapsed < 0 || p.quotaElapsed > p.elapsed || p.utc <= 0)
        return "invalid_saved_time";
    if (in.utc < p.utc)
        return "clock_moved_back";
    if (in.elapsed < p.elapsed)
        return "uptime_reset";
    if (std::abs((in.utc - p.utc) - (in.elapsed - p.elapsed)) > 2)
        return "uptime_mismatch";
    if (p.sleepMs < 0 || in.sleepMs < 0)
        return "sleep_clock_unavailable";
    if (std::abs(in.sleepMs - p.sleepMs) > 1000)
        return "sleep_clock_changed";
    if (in.discontinuity)
        return "network_discontinuity";
    if (!s.ownerKnown)
        return "owner_unknown";
    if (!s.connected)
        return "disconnected";
    if (s.foreign)
        return "foreign_session";
    if (!p.session)
        return "quota_only_checkpoint";
    if (p.session != s.sessionId)
        return "session_changed";
    if (!c.valid)
        return "counters_unavailable";
    if (ip.empty() || ip != p.ip)
        return "ip_changed";
    if (p.guid.empty() || p.guid != c.guid)
        return "adapter_changed";
    if (!p.addressCreated || p.addressCreated != c.addressCreated)
        return "address_lifetime_changed";
    if (p.received > p.lastReceived || p.sent > p.lastSent)
        return "invalid_saved_counters";
    if (p.lastReceived > c.received)
        return "received_counter_reset";
    if (p.lastSent > c.sent)
        return "sent_counter_reset";
    if (p.pendingBytes > p.received && p.pendingBytes - p.received > p.sent)
        return "invalid_pending_bytes";
    return nullptr;
}

TrafficOutput TrafficMonitor::update(const TrafficInput& in, const TrafficCheckpoint* resume) {
    TrafficOutput out;
    auto addRow = [&](const char* event) -> TrafficRow& {
        auto& row = out.rows.emplace_back(Columns);
        row[TimestampUTC] = timestamp(in.utc);
        row[Account] = account;
        row[Event] = event;
        row[DevicesValid] = row[QuotaValid] = "0";
        return row;
    };
    if (logging && !in.logging)
        addRow("Stop");
    if (!in.logging && !in.notify) {
        *this = {};
        return out;
    }

    const bool switched = key != in.key ||
                          (!verifiedKey.empty() && !in.accountKey.empty() && verifiedKey != in.accountKey);
    if (switched || !in.accountKey.empty())
        verifiedKey = in.accountKey;
    if (switched) {
        devices.reset();
        notifyReady = false;
        key = in.key;
    }
    if (!in.notify)
        notifyReady = false;
    account = in.account;
    if (in.logging && (!logging || switched))
        addRow(logging ? "AccountChanged" : "Start");
    if (!logging || !in.logging || switched) {
        previous.reset();
        previousQuota.reset();
        lastMacs.clear();
        sampledAt = in.elapsed;
        carrier = 0;
    }
    logging = in.logging;

    const auto& s = in.snap;
    const auto ip = normalizeIp(in.ip);
    // Active's id identifies a session. A renewal at the same address is not a new device.
    std::set<std::string> current;
    bool validDevices = in.poll && in.freshDevices && s.devicesKnown;
    if (validDevices) {
        for (const auto& device : s.devices) {
            auto address = normalizeIp(device.ip);
            if (address.empty() || !current.insert(address).second) {
                validDevices = false;
                break;
            }
        }
    }
    const bool devicesChanged = validDevices && devices && *devices != current;
    if (devicesChanged && notifyReady) {
        for (const auto& device : s.devices) {
            auto address = normalizeIp(device.ip);
            if (address != ip && !devices->contains(address) && !in.whitelist.contains(address)) {
                out.alerts.push_back(device);
                out.alerts.back().ip = address;
                if (!validUtc(device.since))
                    out.alerts.back().since.clear();
            }
        }
    }
    const bool quota = in.poll && in.freshQuota && s.quotaKnown && s.volumeEnabled && s.limit >= 0 &&
                       s.used >= 0 && std::isfinite(s.limit) && std::isfinite(s.used);
    auto fill = [&](TrafficRow& row) {
        row[LocalIP] = row[LocalDeviceIP] = ip;
        if (in.poll && in.freshDevices && s.ownerKnown)
            row[Connected] = s.connected ? "1" : "0";
        if (in.poll && s.carrierRead && s.carrierId)
            row[CarrierName] = s.provider.empty() ? std::to_string(s.carrierId) : s.provider;
        if (quota) {
            row[QuotaLimitMB] = mb(s.limit);
            row[QuotaUsedMB] = mb(s.used);
            row[QuotaRemainingMB] = mb((std::max)(0.0, s.limit - s.used));
            row[QuotaUpdatedUTC] = row[TimestampUTC];
            row[QuotaValid] = "1";
        }
        if (!validDevices)
            return;
        row[DevicesValid] = "1";
        row[DeviceCount] = std::to_string(s.devices.size());
        if (s.maxDevices >= 0)
            row[DeviceLimit] = std::to_string(s.maxDevices);
        for (const auto& device : s.devices) {
            const auto address = normalizeIp(device.ip);
            append(row[DeviceIPs], address);
            if (auto mac = in.macs.find(device.ip); mac != in.macs.end() && !mac->second.empty())
                append(row[DeviceMAC], address + "=" + mac->second);
            const auto computer = in.computerNames.find(device.id);
            if (computer != in.computerNames.end() && !computer->second.empty())
                append(row[DeviceNetBIOS], address + "=" + computer->second);
            append(row[DeviceSessions], validUtc(device.since) ? address + "=" + device.since : address);
            if (auto entry = in.whitelist.find(address); entry != in.whitelist.end()) {
                const auto& description = entry->second;
                append(row[WhitelistedDevices], description.empty() ? address : address + "=" + description);
            } else if (address != ip)
                append(row[UnknownDevices], address);
        }
    };
    if (logging && in.poll && s.carrierRead && s.carrierId && (in.freshQuota || validDevices)) {
        if (carrier && carrier != s.carrierId) {
            fill(addRow("CarrierChanged"));
            previous.reset();
            previousQuota.reset();
            sampledAt = in.elapsed;
        }
        carrier = s.carrierId;
    }
    if (logging && devicesChanged) {
        auto& row = addRow("DevicesChanged");
        fill(row);
        for (const auto& address : current)
            if (!devices->contains(address))
                append(row[AddedDevices], address);
        for (const auto& address : *devices)
            if (!current.contains(address))
                append(row[RemovedDevices], address);
    }
    bool learnedMac = false;
    if (logging && validDevices) {
        std::erase_if(lastMacs, [&](const auto& entry) {
            return !current.contains(entry.first) || !in.macs.contains(entry.first);
        });
        // Keep observations made between minute samples, without moving the sampling clock.
        for (const auto& [address, mac] : in.macs) {
            if (current.contains(address) && !mac.empty() && lastMacs[address] != mac) {
                lastMacs[address] = mac;
                learnedMac = true;
            }
        }
    }
    if (validDevices) {
        devices = std::move(current);
        notifyReady = in.notify;
    }
    if (!logging)
        return out;

    const auto& c = in.counters;
    if (resume && in.freshQuota) {
        auto& decision = out.restoration;
        decision.quotaError = previousQuota ? "already_initialized" :
                              !quota ? "invalid_volume_quota" : quotaRejection(*resume, in);
        decision.adapterError = decision.quotaError ? "quota_rejected" :
                                previous ? "local_sample_already_recorded" : adapterRejection(*resume, in, ip);
    }
    const bool restored = resume && in.freshQuota && !out.restoration.quotaError;
    const bool restoreBoth = restored && !out.restoration.adapterError;
    if (restoreBoth) {
        const auto& p = *resume;
        auto counters = c;
        counters.received = p.received;
        counters.sent = p.sent;
        previous = Sample{counters, ip, p.accountKey, p.session, p.utc, p.sleepMs};
        previous->restartAnchor = true;
        previousQuota = QuotaSample{p.quotaElapsed, p.carrier, p.accountKey, p.resetUtc, p.period,
                                    p.used, p.limit, p.lastUsed, false, p.pendingBytes};
        sampledAt = p.elapsed;
    }
    if (previous) {
        // A reset can be hidden by subsequent traffic before the next full minute.
        // Track these checks independently of the two values used for subtraction.
        auto& old = *previous;
        if (in.poll && (s.sessionId != old.session || in.accountKey != old.accountKey))
            old.session = 0;
        // The collector timeline starts at sign-in. Only bridge its missing history for
        // the restored delta and the interval starting at that first verified reading.
        if (old.restartAnchor &&
            (!in.comparisonActive || !old.session || s.sessionId != old.session || in.accountKey != old.accountKey ||
             !s.reachable || !s.trusted || !s.authenticated || s.loggedOut || !s.ownerKnown || s.foreign ||
             !s.connected || in.resumed || in.discontinuity || ip != old.ip || in.utc < old.utc ||
             in.elapsed < sampledAt || std::abs((in.utc - old.utc) - (in.elapsed - sampledAt)) > 2 ||
             in.sleepMs < 0 || std::abs(in.sleepMs - old.sleepMs) > 1000))
            old.restartAnchor = false;
        // Sleep alone does not reset Windows counters. Require positive evidence of the
        // same address lifetime on wake, even when the next CSV row is not due yet.
        if (in.discontinuity || (in.poll && !ip.empty() && ip != old.ip) ||
            (in.resumed && (!c.valid || c.guid.empty() || !c.addressCreated || ip.empty() || ip != old.ip)))
            old.interrupted = true;
        if (old.counters.valid && (c.valid || !c.note.empty())) {
            if (!c.valid || c.guid != old.counters.guid || c.addressCreated != old.counters.addressCreated ||
                c.received < old.lastReceived || c.sent < old.lastSent)
                old.interrupted = true;
            old.lastReceived = c.received;
            old.lastSent = c.sent;
        }
    }
    if (quota && previousQuota) {
        auto& old = *previousQuota;
        if (s.used < old.lastUsed || s.limit != old.limit || s.resetUtc != old.resetUtc || s.period != old.period)
            old.reset = true;
        old.lastUsed = s.used;
    }
    // A fallback has no simultaneous server reading. Resume alignment at the next real quota poll.
    // Poll scheduling uses request start times, which can precede completion by a second or two.
    const bool aligned = quota && (restored || !previousQuota || previousQuota->elapsed != sampledAt ||
                                   in.elapsed - sampledAt >= 58);
    if (!aligned && !((in.fallback || in.poll) && needsSample(in.elapsed))) {
        if (learnedMac && !devicesChanged) {
            auto& observed = addRow("MacResolved");
            for (const auto& [address, mac] : in.macs)
                if (devices->contains(address) && !mac.empty())
                    append(observed[DeviceMAC], address + "=" + mac);
        }
        return out;
    }

    auto& row = addRow("Sample");
    fill(row);
    row[AdapterName] = c.name;
    row[AdapterGuid] = c.guid;
    row[Notes] = c.note;
    if (restoreBoth)
        append(row[Notes], "resumed after restart");
    else if (restored) {
        // Uptime and adapter counters may have restarted. Only compare server totals.
        row[QuotaDeltaMB] = mb(s.used - resume->used);
        append(row[Notes], "quota resumed after restart, incomplete adapter interval");
        if (resume->utc > 0 && in.utc >= resume->utc && resume->quotaElapsed >= 0 &&
            resume->elapsed >= resume->quotaElapsed && resume->elapsed - resume->quotaElapsed <= resume->utc) {
            const auto start = resume->utc - (resume->elapsed - resume->quotaElapsed);
            append(row[Notes], "quota interval " + std::to_string(in.utc - start) + " s");
        }
    }
    if (c.valid) {
        row[ReceivedBytes] = std::to_string(c.received);
        row[SentBytes] = std::to_string(c.sent);
    } else if (c.note.empty())
        append(row[Notes], "adapter unavailable");
    if (!quota)
        append(row[Notes], s.quotaKnown ? "no fresh volume quota" : "quota unavailable");
    if (previous && previous->interrupted)
        append(row[Notes], "network discontinuity");

    // Each local interval belongs to exactly one CSV row, even if quota arrives in the same second.
    std::optional<std::uint64_t> intervalBytes;
    if (previous && in.elapsed >= sampledAt) {
        row[IntervalSeconds] = std::to_string(in.elapsed - sampledAt);
        const auto& old = *previous;
        if (!old.interrupted && c.valid && old.counters.valid && ip == old.ip && !ip.empty()) {
            const auto received = c.received - old.counters.received;
            const auto sent = c.sent - old.counters.sent;
            row[ReceivedDeltaBytes] = std::to_string(received);
            row[SentDeltaBytes] = std::to_string(sent);
            if (sent <= (std::numeric_limits<std::uint64_t>::max)() - received) {
                const auto total = received + sent;
                const double local = static_cast<double>(total) / 1'000'000;
                row[TotalDeltaBytes] = std::to_string(total);
                row[TotalDeltaMB] = mb(local);
                intervalBytes = total;
                out.restartAccountConfirmed = old.restartAnchor && in.poll;
            } else
                append(row[Notes], "total counter overflow");
        }
    }
    // Accumulate only for comparison. Never emit these bytes again in the local delta columns.
    if (previousQuota) {
        auto& base = *previousQuota;
        if (!intervalBytes)
            base.localBytes.reset();
        else if (base.localBytes) {
            if (*intervalBytes <= (std::numeric_limits<std::uint64_t>::max)() - *base.localBytes)
                *base.localBytes += *intervalBytes;
            else {
                base.localBytes.reset();
                append(row[Notes], "comparison counter overflow");
            }
        }
        if (quota && base.reset)
            append(row[Notes], "quota reset or changed");
        else if (quota && (restored || in.elapsed > base.elapsed)) {
            const double delta = s.used - base.used;
            row[QuotaDeltaMB] = mb(delta);
            if (base.elapsed != sampledAt)
                append(row[Notes], "quota interval " + std::to_string(in.elapsed - base.elapsed) + " s");
            if (base.localBytes)
                row[DifferenceMB] = mb(delta - static_cast<double>(*base.localBytes) / 1'000'000);
            else
                append(row[Notes], "incomplete adapter interval");
        }
    }
    if (quota)
        previousQuota = QuotaSample{in.elapsed, s.carrierRead ? s.carrierId : 0, in.accountKey, s.resetUtc,
                                    s.period, s.used, s.limit};
    previous = Sample{c, ip, in.accountKey, s.connected && s.ownerKnown && !s.foreign ? s.sessionId : 0,
                      in.utc, in.sleepMs};
    previous->restartAnchor = restoreBoth && out.restartAccountConfirmed;
    sampledAt = in.elapsed;
    return out;
}
} // namespace quota
