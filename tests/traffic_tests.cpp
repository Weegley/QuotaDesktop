#include "traffic.h"
#include "app_usage.h"
#include <windows.h>
#include <cmath>
#include <algorithm>
#include <iostream>
#include <limits>
#include <stdexcept>

namespace {
using namespace quota;
#define CHECK(x)                                                                                                  \
    do {                                                                                                          \
        if (!(x))                                                                                                 \
            throw std::runtime_error("check failed at line " + std::to_string(__LINE__) + ": " #x);               \
    } while (false)

const Device pc{11, "192.0.2.1", "2023-12-31T23:50:00Z", 80};
const Device phone{12, "192.0.2.2", "2023-12-31T23:58:07.125Z", 140};
const Device tablet{13, "2001:0DB8:0::2", "2023-12-31T23:59:51Z", 420};
struct Fixture {
    Snapshot s;
    Whitelist list;
    TrafficMonitor monitor;
    TrafficInput in{
        "a",   "Master", pc.ip, 0,    0, true, true,
        false, true,     true,  true, s, list, {"Ethernet", "{A}", "", 5'000'000'000, 7'000'000'000, true, 123}};
    Fixture() {
        s.reachable = s.trusted = s.authenticated = s.connected = s.ownerKnown = true;
        s.devicesKnown = s.quotaKnown = s.volumeEnabled = true;
        s.devices = {pc};
        s.sessionId = pc.id;
        s.maxDevices = 5;
        s.carrierRead = true;
        s.carrierId = 1;
        s.provider = "Ship";
        s.limit = 100;
        s.used = 12.25;
        s.resetUtc = "2024-01-02T00:00:00Z";
    }
    TrafficOutput run(Id seconds, const TrafficCheckpoint* resume = nullptr) {
        in.utc = 1'704'067'170 + seconds;
        in.elapsed = seconds;
        return monitor.update(in, resume);
    }
};
TrafficRow event(const TrafficOutput& out, const std::string& name) {
    auto row = std::find_if(out.rows.begin(), out.rows.end(), [&](const auto& r) { return r.at(1) == name; });
    CHECK(row != out.rows.end() && row->size() == 35);
    return *row;
}
void switches() {
    {
        Fixture f;
        f.in.accountKey = "first";
        f.run(0);
        f.in.freshQuota = false;
        f.in.accountKey.clear();
        f.run(30);
        f.in.accountKey = "second";
        f.in.freshQuota = true;
        f.s.used += 40;
        f.in.counters.received += 4000000;
        auto changed = f.run(60);
        CHECK(event(changed, "AccountChanged")[2] == "Master");
        CHECK(event(changed, "Sample")[8].empty() && event(changed, "Sample")[19].empty());
        f.s.used += 1;
        f.in.counters.received += 2000000;
        auto next = event(f.run(120), "Sample");
        CHECK(std::stod(next[8]) == 1 && std::stod(next[19]) == 2);
    }
    for (int flags = 0; flags < 4; ++flags) {
        Fixture f;
        f.in.logging = (flags & 1) != 0;
        f.in.notify = (flags & 2) != 0;
        auto first = f.run(0);
        CHECK(first.alerts.empty() && first.rows.empty() == !f.in.logging);
        CHECK(!f.monitor.needsSample(59) && f.monitor.needsSample(60) == f.in.logging);
        f.s.devices.push_back(phone);
        auto next = f.run(10);
        CHECK(next.alerts.size() == size_t(f.in.notify) && next.rows.empty() == !f.in.logging);
        f.in.logging = f.in.notify = false;
        auto stop = f.run(20);
        if (flags & 1)
            CHECK(event(stop, "Stop")[2] == "Master");
        else
            CHECK(stop.rows.empty());
        CHECK(!f.monitor.needsSample(100));
        f.in.logging = f.in.notify = true;
        auto restarted = f.run(200);
        CHECK(restarted.alerts.empty() && event(restarted, "Sample")[18].empty());
    }
}
void devices() {
    {
        Fixture f;
        f.s.devices.push_back(phone);
        f.run(0);
        f.in.freshQuota = false;
        f.in.macs[phone.ip] = "02:00:11:22:33:44";
        const auto observed = event(f.run(15), "MacResolved");
        CHECK(observed[34] == phone.ip + "=02:00:11:22:33:44" && observed[10] == "0");
        CHECK(f.run(30).rows.empty());
        f.in.freshQuota = true;
        CHECK(event(f.run(60), "Sample")[34] == observed[34]);
        f.in.freshQuota = false;
        f.in.macs.clear();
        CHECK(f.run(65).rows.empty());
        f.in.macs[phone.ip] = "02:00:11:22:33:44";
        CHECK(event(f.run(75), "MacResolved")[34] == observed[34]);
        f.in.freshDevices = false;
        CHECK(f.run(80).rows.empty());
    }
    Fixture f;
    f.list[phone.ip] = "Мостик; \"Phone\"";
    f.s.devices.clear();
    CHECK(f.run(0).alerts.empty());
    f.s.devices = {pc, phone, tablet};
    f.in.computerNames = {{pc.id, "CAPTAIN"}, {phone.id, "BRIDGE"}};
    f.in.macs = {{phone.ip, "02:11:22:33:44:55"}};
    auto together = f.run(5);
    CHECK(together.alerts.size() == 1 && together.alerts[0].ip == "2001:db8::2");
    auto change = event(together, "DevicesChanged");
    CHECK(change[22] == "3" && change[23] == "5" && change[28] == "1");
    CHECK(change[24] == "192.0.2.1, 192.0.2.2, 2001:db8::2" && change[26] == change[24]);
    CHECK(change[25].find(phone.ip + "=" + phone.since) != std::string::npos);
    CHECK(change[30] == phone.ip + "=" + f.list.at(phone.ip) && change[31] == "2001:db8::2");
    CHECK(change[33] == "192.0.2.1=CAPTAIN, 192.0.2.2=BRIDGE");
    CHECK(change[34] == phone.ip + "=02:11:22:33:44:55");
    CHECK(change[32] == pc.ip && change[18].empty());
    f.s.devices[0].remaining = 3600;
    f.s.devices[0].id = ++f.s.sessionId;
    f.s.devices[2].ip = "2001:db8::2";
    std::reverse(f.s.devices.begin(), f.s.devices.end());
    auto renew = f.run(10);
    CHECK(renew.alerts.empty() && renew.rows.empty());

    f.list.clear();
    f.list["2001:db8::2"] = "";
    CHECK(f.run(15).alerts.empty());
    CHECK(change[30].find("Мостик") != std::string::npos);
    f.in.freshDevices = false;
    f.s.devices.clear();
    CHECK(f.run(20).rows.empty());
    f.in.freshDevices = true;
    f.s.devices = {{22, "invalid", ""}};
    CHECK(f.run(25).rows.empty());
    f.s.devices = {pc, phone, tablet};
    auto restored = f.run(30);
    CHECK(restored.alerts.empty() && restored.rows.empty());
    f.s.devices = {pc};
    auto removed = event(f.run(35), "DevicesChanged");
    CHECK(removed[27] == "192.0.2.2, 2001:db8::2" && removed[26].empty());
    f.s.devices = {pc, phone, tablet};
    f.s.devices[1].since = "not a UTC timestamp";
    auto again = f.run(40);
    CHECK(again.alerts.size() == 1 && again.alerts[0].ip == phone.ip && again.alerts[0].since.empty());
    CHECK(event(again, "DevicesChanged")[25].find("not a UTC") == std::string::npos);
    CHECK(f.run(45).alerts.empty());

    f.in.key = "b";
    f.in.account = "Other";
    f.list.clear();
    auto other = f.run(50);
    CHECK(event(other, "AccountChanged")[2] == "Other" && other.alerts.empty());
    CHECK(event(other, "Sample")[8].empty());
    f.in.logging = false;
    f.s.devices.clear();
    f.run(55);
    f.s.devices = {tablet};
    CHECK(f.run(60).alerts.size() == 1);
    f.list["2001:db8::2"] = "Tablet";
    f.s.devices.clear();
    f.run(65);
    f.s.devices = {tablet};
    CHECK(f.run(70).alerts.empty());
}
void enablingAlerts() {
    Fixture f;
    f.in.notify = false;
    f.run(0);
    f.in.notify = true;
    f.in.poll = false;
    f.run(3);
    f.in.poll = true;
    f.s.devices.push_back(phone);
    auto baseline = f.run(10);
    CHECK(baseline.alerts.empty() && event(baseline, "DevicesChanged")[26] == phone.ip);
    f.s.devices.push_back(tablet);
    CHECK(f.run(20).alerts.size() == 1);
}
void intervals() {
    Fixture f;
    auto start = f.run(0);
    CHECK(event(start, "Start")[0] == "2023-12-31T23:59:30Z");
    auto first = event(start, "Sample");
    CHECK(first[8].empty() && first[18].empty() && first[20].empty() && first[21].empty());
    CHECK(first[14] == "5000000000" && first[15] == "7000000000" && first[22] == "1");
    f.s.used += 0.5;
    f.in.counters.received += 100'000;
    f.s.devices.push_back(phone);
    CHECK(f.run(20).rows.size() == 1);
    f.s.used += 1;
    f.in.counters.received += 900'000;
    f.in.counters.sent += 250'001;
    auto sample = event(f.run(59), "Sample");
    CHECK(sample[0] == "2024-01-01T00:00:29Z" && sample[9] == sample[0]);
    CHECK(sample[5] == "100" && sample[6] == "13.75" && sample[7] == "86.25" && sample[8] == "1.5");
    CHECK(sample[16] == "1000000" && sample[17] == "250001" && sample[18] == "1250001");
    CHECK(sample[19] == "1.250001" && sample[20] == "0.249999" && sample[21] == "59");
    f.s.used = 100;
    CHECK(event(f.run(119), "Sample")[7] == "0");
    f.s.used = 1;
    CHECK(event(f.run(179), "Sample")[8].empty());
    f.s.limit = 120;
    CHECK(event(f.run(239), "Sample")[8].empty());
    f.s.resetUtc = "2024-01-03T00:00:00Z";
    CHECK(event(f.run(299), "Sample")[20].empty());
    ++f.s.carrierId;
    auto switched = f.run(309);
    CHECK(event(switched, "CarrierChanged")[3] == "Ship");
    CHECK(event(switched, "Sample")[8].empty() && event(switched, "Sample")[18].empty());
    f.monitor = {};
    auto restart = f.run(370);
    CHECK(event(restart, "Sample")[18].empty() && restart.alerts.empty());
}
void counters() {
    Fixture f;
    f.run(0);
    f.in.counters.received = 0;
    CHECK(event(f.run(60), "Sample")[18].empty());
    ++f.in.counters.sent;
    CHECK(event(f.run(120), "Sample")[20] == "-0.000001");
    f.in.counters.guid = "{B}";
    CHECK(event(f.run(180), "Sample")[18].empty());
    ++f.in.counters.addressCreated;
    CHECK(event(f.run(240), "Sample")[18].empty());
    f.in.ip = "192.0.2.3";
    CHECK(event(f.run(300), "Sample")[18].empty());
    f.in.discontinuity = true;
    f.run(310);
    f.in.discontinuity = false;
    CHECK(event(f.run(600), "Sample")[18].empty());
    f.in.counters.valid = false;
    auto missing = event(f.run(660), "Sample");
    CHECK(missing[14].empty() && missing[18].empty() && !missing[29].empty());
    f.in.counters.valid = true;
    CHECK(event(f.run(720), "Sample")[18].empty());
    f.in.counters.sent = f.in.counters.received = (std::numeric_limits<std::uint64_t>::max)();
    auto huge = event(f.run(780), "Sample");
    CHECK(huge[18].empty() && huge[20].empty() && !huge[29].empty());
}
void resetsBetweenSamples() {
    Fixture f;
    f.run(0);
    f.s.used += 10;
    f.in.counters.sent += 10;
    CHECK(f.run(15).rows.empty());
    f.s.used -= 5;
    f.in.counters.sent -= 5;
    CHECK(f.run(30).rows.empty());
    f.s.used += 10;
    f.in.counters.sent += 10;
    auto reset = event(f.run(60), "Sample");
    CHECK(reset[8].empty() && reset[18].empty() && reset[20].empty());
    CHECK(event(f.run(120), "Sample")[20] == "0");
}
void stale() {
    Fixture f;
    f.run(0);
    f.in.poll = f.in.freshQuota = f.in.freshDevices = false;
    f.in.fallback = true;
    f.in.counters.received += 40;
    auto offline = event(f.run(60), "Sample");
    CHECK(offline[18] == "40" && offline[20].empty() && offline[8].empty() && offline[9].empty());
    CHECK(offline[3].empty() && offline[4].empty());
    CHECK(offline[10] == "0" && offline[28] == "0" && offline[22].empty() && offline[27].empty());
    f.in.fallback = false;
    f.in.poll = f.in.freshQuota = f.in.freshDevices = true;
    f.s.used += 10;
    f.s.devices.push_back(phone);
    auto restored = f.run(70);
    CHECK(restored.alerts.size() == 1);
    auto resumed = event(restored, "Sample");
    CHECK(resumed[8] == "10" && resumed[18] == "0" && resumed[20] == "9.99996");
    f.s.used += 5;
    CHECK(event(f.run(130), "Sample")[8] == "5");
}
void restartComparison() {
    const AppAccount account{std::string(64, 'a'), "Master"};
    Fixture f;
    f.in.accountKey = account.key;
    f.in.comparisonActive = true;
    f.in.sleepMs = 500;
    f.run(100);
    const auto saved = f.monitor.checkpoint();
    CHECK(saved);
    f.monitor = {};
    f.in.counters.received += 5'616'088;
    f.s.used += 2.02;
    auto first = f.run(158, &*saved);
    AppTimeline timeline;
    timeline.select(f.in.utc + 1, account); // UI confirms login after the paired reading.
    CHECK(timeline.at(f.in.utc, 1).key.empty());
    const auto dir = std::filesystem::temp_directory_path() /
                     ("quota-restart-" + std::to_string(GetCurrentProcessId()));
    CHECK(std::filesystem::create_directory(dir));
    TrafficWriter writer(dir, true);
    auto write = [&](const TrafficOutput& result, bool recovered) {
        CHECK(result.restartAccountConfirmed == recovered);
        auto row = event(result, "Sample");
        auto parts = splitComparison(row, account, timeline, f.in.utc, result.restartAccountConfirmed);
        CHECK(parts.size() == 1 && parts.front().first == row && parts.front().second == account);
        writer.enqueue(appComparison(parts.front().first, parts.front().second));
    };
    write(first, true);
    CHECK(f.run(173).rows.empty());
    f.in.counters.sent += 1'348'566;
    f.s.used += 4.53;
    write(f.run(219), true);
    write(f.run(279), false);
    writer.finish();
    CHECK(!writer.takeError());
    for (const auto& report : {readApps(dir, {1704067200}), readApps(dir, {1704067200}, account.key)}) {
        CHECK(report.adapterKnown && report.quotaKnown);
        CHECK(std::abs(report.adapterMB - 6.964654) < 1e-8);
        CHECK(std::abs(report.quotaMB - 6.55) < 1e-8);
    }
    auto unknown = readApps(dir, {1704067200}, std::string{});
    CHECK(!unknown.adapterKnown && !unknown.quotaKnown);
    std::filesystem::remove_all(dir);

    auto interrupted = [&](auto change) {
        f.monitor = {};
        CHECK(f.run(158, &*saved).restartAccountConfirmed);
        change(true);
        f.run(173);
        change(false);
        CHECK(!f.run(219).restartAccountConfirmed);
    };
    interrupted([&](bool on) { f.s.ownerKnown = !on; });
    interrupted([&](bool on) { f.s.sessionId = on ? phone.id : pc.id; });
    interrupted([&](bool on) { f.in.comparisonActive = !on; });
    interrupted([&](bool on) { f.in.resumed = on; });
    interrupted([&](bool on) { f.in.ip = on ? phone.ip : pc.ip; });
    interrupted([&](bool on) { f.in.accountKey = on ? "other" : account.key; });
    f.monitor = {};
    f.in.counters.guid = "{B}";
    auto partial = f.run(158, &*saved);
    CHECK(partial.restoration.adapterError && !partial.restartAccountConfirmed);
    CHECK(!f.run(219).restartAccountConfirmed);
}
void restarts() {
    Fixture f;
    f.in.accountKey = "ship-account";
    f.in.sleepMs = 500;
    f.run(100);
    auto saved = f.monitor.checkpoint();
    CHECK(saved);
    f.monitor = {};
    f.in.counters.received += 2'618'038;
    auto result = f.run(105, &*saved);
    CHECK(!result.restoration.quotaError && !result.restoration.adapterError);
    auto resumed = event(result, "Sample");
    CHECK(resumed[8] == "0" && resumed[18] == "2618038" && resumed[20] == "-2.618038" &&
          resumed[21] == "5" && resumed[29] == "resumed after restart");
    f.in.counters.sent += 633927;
    f.s.used += 4.09;
    auto normal = event(f.run(165), "Sample");
    CHECK(normal[8] == "4.09" && normal[18] == "633927" && normal[20] == "3.456073");
    // The last local interval was already logged, but still belongs in the quota comparison.
    f.in.freshQuota = false;
    f.in.counters.sent += 120000;
    CHECK(event(f.run(225), "Sample")[18] == "120000");
    saved = f.monitor.checkpoint();
    CHECK(saved && saved->pendingBytes == 120000);
    f.monitor = {};
    f.in.freshQuota = true;
    f.in.counters.received += 130000;
    f.s.used += 1;
    auto bridged = event(f.run(230, &*saved), "Sample");
    CHECK(bridged[8] == "1" && bridged[18] == "130000" && bridged[20] == "0.75");
    CHECK(bridged[29].find("65 s") != std::string::npos);
    saved = f.monitor.checkpoint();
    CHECK(saved && saved->pendingBytes == 0);
    f.monitor = {};
    ++f.in.counters.sent;
    f.s.used += 0.01;
    auto rapid = event(f.run(230, &*saved), "Sample");
    CHECK(rapid[18] == "1" && rapid[8] == "0.01" && rapid[20] == "0.009999");
    auto reject = [&](const std::string& reason, auto change) {
        auto bad = *saved;
        change(bad);
        f.monitor = {};
        auto result = f.run(235, &bad);
        CHECK(result.restoration.quotaError && result.restoration.quotaError == reason);
        CHECK(result.restoration.adapterError && std::string(result.restoration.adapterError) == "quota_rejected");
        auto fresh = event(result, "Sample");
        CHECK(fresh[8].empty() && fresh[18].empty() && fresh[20].empty());
    };
    reject("account_changed", [](auto& p) { p.accountKey = "other"; });
    reject("carrier_changed", [](auto& p) { ++p.carrier; });
    reject("limit_changed", [](auto& p) { ++p.limit; });
    reject("period_changed", [](auto& p) { p.period = "other"; });
    reject("invalid_reset_time", [](auto& p) { p.resetUtc.clear(); });
    reject("usage_decreased", [](auto& p) { ++p.lastUsed; });
    auto quotaOnly = [&](const std::string& reason, auto change) {
        auto old = *saved;
        change(old);
        f.monitor = {};
        auto result = f.run(235, &old);
        CHECK(result.restoration.adapterError && result.restoration.adapterError == reason);
        CHECK(!result.restoration.quotaError);
        auto fresh = event(result, "Sample");
        CHECK(fresh[8] == "0.01" && fresh[18].empty() && fresh[20].empty() && fresh[21].empty());
    };
    quotaOnly("session_changed", [](auto& p) { ++p.session; });
    quotaOnly("adapter_changed", [](auto& p) { p.guid = "{B}"; });
    quotaOnly("address_lifetime_changed", [](auto& p) { ++p.addressCreated; });
    quotaOnly("ip_changed", [](auto& p) { p.ip = "192.0.2.3"; });
    quotaOnly("sleep_clock_changed", [](auto& p) { p.sleepMs += 10000; });
    quotaOnly("uptime_mismatch", [](auto& p) { p.utc -= 100; });
    quotaOnly("uptime_reset", [](auto& p) { p.elapsed += 1000; });
    quotaOnly("sent_counter_reset", [](auto& p) { p.lastSent += 50; });
    quotaOnly("invalid_pending_bytes", [](auto& p) { p.pendingBytes = UINT64_MAX; });
    f.in.resumed = true;
    quotaOnly("wake_detected", [](auto&) {});
    f.in.resumed = false;
    f.in.discontinuity = true;
    quotaOnly("network_discontinuity", [](auto&) {});
    f.run(240);
    CheckpointDecision decision;
    auto offline = f.monitor.checkpoint(&decision);
    CHECK(offline && !offline->session && !decision.quotaError && decision.adapterError);
    CHECK(std::string(decision.adapterError) == "network_discontinuity");
}

void reboot() {
    Fixture f;
    f.in.accountKey = "ship-account";
    f.in.sleepMs = 500;
    f.s.limit = 102400;
    f.s.used = 22280.19;
    f.run(90000);
    auto saved = f.monitor.checkpoint();
    CHECK(saved);
    f.monitor = {};
    auto after = [&](Id uptime) {
        f.in.elapsed = uptime;
        f.in.utc = saved->utc + 43 + uptime;
        return f.monitor.update(f.in, &*saved);
    };
    f.in.freshQuota = f.in.freshDevices = f.s.reachable = f.s.authenticated = false;
    f.in.accountKey.clear();
    f.in.counters = {};
    f.in.discontinuity = true;
    CHECK(after(33).rows.size() == 1); // Start while Windows is still bringing up Wi-Fi
    f.in.discontinuity = false;
    f.in.freshQuota = f.in.freshDevices = f.s.reachable = f.s.authenticated = true;
    f.in.accountKey = saved->accountKey;
    f.in.sleepMs = 0;
    f.in.counters = {"Wi-Fi", "{A}", "", 2728116, 2761378, true, 456};
    f.s.used = 22283.51;
    auto first = event(after(72), "Sample");
    CHECK(first[8] == "3.32" && first[16].empty() && first[17].empty() && first[18].empty());
    CHECK(first[19].empty() && first[20].empty() && first[21].empty());
    CHECK(first[29].find("quota interval 115 s") != std::string::npos);
    CHECK(after(73).rows.empty());
    f.s.used = 22294.71;
    f.in.counters.received += 7000000;
    f.in.counters.sent += 558611;
    auto second = event(after(132), "Sample");
    CHECK(second[8] == "11.2" && second[18] == "7558611" && second[20] == "3.641389");
    auto next = f.monitor.checkpoint();
    CHECK(next && next->used == 22294.71 && next->pendingBytes == 0);
    // Two local-only samples while waiting for login, then a different session on the same account.
    f.monitor = {};
    f.in.accountKey.clear();
    f.in.freshQuota = f.in.freshDevices = f.s.authenticated = false;
    f.in.counters.received = 100;
    f.in.counters.sent = 0;
    after(10);
    CHECK(event(after(70), "Sample")[18].empty());
    f.in.counters.sent = 1234;
    CHECK(event(after(130), "Sample")[18] == "1234");
    ++f.s.sessionId;
    f.in.freshQuota = f.in.freshDevices = f.s.authenticated = true;
    f.in.accountKey = saved->accountKey;
    f.in.counters.sent += 55;
    auto late = event(after(140), "Sample");
    CHECK(late[8] == "14.52" && late[18] == "55" && late[20].empty());
    f.s.used += 1;
    f.in.counters.sent += 200;
    auto normal = event(after(200), "Sample");
    CHECK(normal[8] == "1" && normal[18] == "200" && normal[20] == "0.9998");
}
void sleepResume() {
    Fixture f;
    f.in.accountKey = "ship-account";
    f.in.sleepMs = 0;
    f.s.limit = 102400;
    f.s.used = 23771.03;
    f.in.counters = {"Wi-Fi", "{A}", "", 1207698, 149757, true, 456};
    f.run(0);
    // A fresh quota read after opening the lid precedes the next minute sample.
    f.in.resumed = true;
    f.in.sleepMs = 4000;
    f.s.used = 23771.81;
    f.in.counters.received += 100000;
    CHECK(f.run(44).rows.empty());
    f.in.resumed = false;
    f.in.poll = f.in.freshQuota = f.in.freshDevices = false;
    f.in.fallback = true;
    f.in.counters.received = 3881764;
    f.in.counters.sent = 3246380;
    auto local = event(f.run(63), "Sample");
    CHECK(local[8].empty() && local[20].empty() && local[29] == "no fresh volume quota");
    CHECK(local[16] == "2674066" && local[17] == "3096623" && local[18] == "5770689" && local[21] == "63");
    auto saved = f.monitor.checkpoint();
    CHECK(saved && saved->session == pc.id && saved->pendingBytes == 5770689);
    f.in.poll = f.in.freshQuota = f.in.freshDevices = true;
    f.in.fallback = false;
    f.s.used = 23777.51;
    f.in.counters.received = 4407815;
    f.in.counters.sent = 4366043;
    auto next = event(f.run(104), "Sample");
    CHECK(next[8] == "6.48" && next[18] == "1645714" && next[20] == "-0.936403" && next[21] == "41");
    CHECK(next[29] == "quota interval 104 s" && std::stoull(local[18]) + std::stoull(next[18]) == 7416403);
    saved = f.monitor.checkpoint();
    CHECK(saved && saved->pendingBytes == 0);
    CHECK(event(f.run(164), "Sample")[20] == "0");

    // A reset or address change seen only at wake still invalidates the entire minute.
    auto interrupted = [](auto change) {
        Fixture g;
        g.run(0);
        auto before = g.in.counters;
        g.in.resumed = true;
        change(g.in);
        CHECK(g.run(44).rows.empty());
        g.in.resumed = false;
        g.in.discontinuity = false;
        g.in.ip = pc.ip;
        g.in.counters = before;
        ++g.in.counters.received;
        auto gap = event(g.run(60), "Sample");
        CHECK(gap[8] == "0" && gap[18].empty() && gap[20].empty());
        CHECK(gap[29].find("network discontinuity") != std::string::npos);
        CHECK(event(g.run(120), "Sample")[20] == "0");
    };
    interrupted([](auto& in) { in.counters = {}; });
    interrupted([](auto& in) { ++in.counters.addressCreated; });
    interrupted([](auto& in) { in.counters.guid = "{B}"; });
    interrupted([](auto& in) { in.ip = "192.0.2.3"; });
    interrupted([](auto& in) { --in.counters.received; });
    interrupted([](auto& in) { --in.counters.sent; });
    interrupted([](auto& in) { in.discontinuity = true; });
}
void quotaGaps() {
    Fixture f;
    f.s.limit = 102400;
    f.s.used = 22120.14;
    f.run(0);
    f.s.used = 22122.83;
    CHECK(f.run(14).rows.empty()); // Usage refresh before a full sample is due
    f.in.freshQuota = false;
    f.in.counters.received += 643074;
    auto cached = event(f.run(60), "Sample");
    CHECK(cached[8].empty() && cached[18] == "643074" && cached[20].empty());
    f.in.freshQuota = true;
    f.s.used = 22124.06;
    f.in.counters.sent += 51845;
    auto recovered = event(f.run(74), "Sample");
    CHECK(recovered[8] == "3.92" && recovered[18] == "51845" && recovered[20] == "3.225081");
    CHECK(recovered[21] == "14" && recovered[29].find("74 s") != std::string::npos);
    f.s.used = 22125.17;
    f.in.counters.received += 189092;
    auto next = event(f.run(133), "Sample");
    CHECK(next[8] == "1.11" && next[18] == "189092" && next[20] == "0.920908");
    CHECK(std::stoull(cached[18]) + std::stoull(recovered[18]) + std::stoull(next[18]) == 884011);

    enum Scenario { Continuous, Interrupted, MissingCounters, Overflow, NewCarrier, NewAccount, NewPeriod };
    for (auto scenario : {Continuous, Interrupted, MissingCounters, Overflow, NewCarrier, NewAccount, NewPeriod}) {
        Fixture g;
        g.run(0);
        g.in.freshQuota = false;
        g.in.counters.sent += 100;
        if (scenario == Interrupted)
            g.in.discontinuity = true;
        if (scenario == MissingCounters)
            g.in.counters.valid = false;
        if (scenario == Overflow)
            g.in.counters.received = (std::numeric_limits<std::uint64_t>::max)() - 100;
        auto a = event(g.run(60), "Sample");
        CHECK(a[8].empty() && a[20].empty());
        g.in.discontinuity = false;
        g.in.counters.valid = true;
        g.in.counters.sent += scenario == Overflow ? 6'000'000'000ULL : 200;
        if (scenario == NewCarrier)
            ++g.s.carrierId;
        if (scenario == NewAccount)
            g.in.key = "b";
        auto b = g.run(120);
        if (scenario != NewCarrier && scenario != NewAccount)
            CHECK(event(b, "Sample")[8].empty());
        g.in.freshQuota = true;
        g.s.used += 3;
        if (scenario == NewPeriod)
            g.s.resetUtc = "2024-02-01T00:00:00Z";
        g.in.counters.sent += 5;
        auto c = event(g.run(120), "Sample"); // same-second recovery
        const bool reset = scenario == NewCarrier || scenario == NewAccount || scenario == NewPeriod;
        CHECK(c[8] == (reset ? "" : "3"));
        CHECK(c[20] == (scenario == Continuous ? "2.999695" : ""));
        if (scenario == Continuous)
            CHECK(a[18] == "100" && event(b, "Sample")[18] == "200" && c[18] == "5");
        g.s.used += 1;
        ++g.in.counters.sent;
        auto d = event(g.run(180), "Sample");
        CHECK(d[8] == "1" && d[18] == "1" && d[20] == "0.999999");
    }
}
} // namespace

int main() {
    try {
        CHECK(normalizeIp("2001:0DB8:0:0:0:0:0:1") == "2001:db8::1");
        CHECK(normalizeIp("192.0.2.1") == pc.ip);
        for (auto invalid : {"", "256.2.3.4", "1.2.3", "172.16.0.1/24", "bad", "fe80::1%3", "[::1]", ":::"})
            CHECK(normalizeIp(invalid).empty());
        CHECK(normalizeIp(std::string("::1\0ignored", 11)).empty());
        switches();
        devices();
        enablingAlerts();
        intervals();
        counters();
        resetsBetweenSamples();
        stale();
        quotaGaps();
        restartComparison();
        restarts();
        reboot();
        sleepResume();
        std::cout << "Traffic tests passed\n";
    } catch (const std::exception& e) {
        std::cerr << e.what() << '\n';
        return 1;
    }
}
