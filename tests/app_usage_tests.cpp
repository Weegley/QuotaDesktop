#include "app_usage.h"
#include <windows.h>
#include <cassert>
#include <fstream>
using namespace quota;
namespace fs = std::filesystem;

static void scopedExclusions() {
    const std::string a(64, 'a'), b(64, 'b'), upperA(64, 'A'), other(64, 'c');
    const std::string lan = "{00112233-ABCD-4567-89AB-CCDD11223344}";
    const std::string lowerLan = "{00112233-abcd-4567-89ab-ccdd11223344}";
    const std::string wifi = "{00112233-ABCD-4567-89AB-CCDD11223345}";
    const auto both = "|accounts=" + b + "," + upperA + "|network=" + lowerLan;
    const auto rules =
        exclusions("sync.exe@192.0.2.0/24" + both + "\n*@dualog.pc|network=" + lan + "|accounts=" + a +
                   "\nsync.exe|accounts=" + b + "\nother.exe|network=" + wifi + "\nold.exe");
    assert(rules.size() == 5 && rules[0].accounts == std::vector<std::string>({a, b}) && rules[0].network == lan &&
           rules[0].matches("sync.exe", "192.0.2.10"));
    assert(rules[0].applies(a, lan) && rules[0].applies(b, lan) && rules[0].applies(upperA, lowerLan));
    assert(!rules[0].applies(other, lan) && !rules[0].applies(a, wifi) && !rules[0].applies("", lan) &&
           !rules[0].applies(a, ""));
    assert(rules[1].host == "dualog.pc" && rules[1].applies(a, lan) && !rules[1].applies(b, lan));
    assert(rules[2].applies(b, "") && !rules[2].applies("", lan));
    assert(rules[3].applies("", wifi) && !rules[3].applies(a, ""));
    assert(rules[4].applies("", "") && rules[4].applies(a, wifi));
    for (const auto& bad : std::vector<std::string>{
             "|", "|unknown=x", "|accounts=", "|accounts=" + a + ",", "|accounts=," + b,
             "|accounts=" + a + "," + upperA, "|accounts=" + a + "|accounts=" + b, "|accounts=" + a.substr(1),
             "|accounts=" + std::string(64, 'g'), "|network=", "|network=Bridge",
             "|network=" + lan + "|network=" + wifi, "|network=" + lan + "|", "|network=" + lan.substr(1),
             "|network={00000000-0000-0000-0000-000000000000}",
             "|network={00112233-ABCD-4567-89AB-CCDD1122334Z}"}) {
        try {
            exclusions("old.exe\r\nsync.exe@dualog.pc" + bad);
            assert(false);
        } catch (const std::invalid_argument& e) {
            assert(std::string_view(e.what()) == "2");
        }
    }
    std::string many = "sync.exe|accounts=";
    for (int i = 0; i < 100; ++i) {
        const auto id = std::to_string(i);
        if (i)
            many += ',';
        many += std::string(64 - id.size(), '0') + id;
    }
    assert(exclusions(many).at(0).accounts.size() == 100);

    AppTimeline accounts, networks;
    const AppAccount first{a, "first"}, second{b, "second"};
    accounts.select(7000, first);
    accounts.select(7350, second);
    networks.observe(7000, {lan, {}});
    networks.observe(7325, {lan, {}});
    networks.observe(7330, {wifi, {}});
    networks.observe(7370, {wifi, {}});
    assert(networks.at(7324, 1).key == lan && networks.at(7331, 1).key == wifi);
    for (Id t = 7325; t <= 7330; ++t)
        assert(networks.at(t, 1).key.empty());
    assert(networks.at(7320, 60).key.empty() && networks.at(7260, 60).key == lan);
    // Out of order, two networks and two accounts inside one UTC minute.
    AppBatch batch;
    batch.flows = {
        {"sync.exe", "", "192.0.2.1", 1, 0, 7320, 7351},  {"sync.exe", "", "192.0.2.1", 2, 0, 7320, 7331},
        {"sync.exe", "", "192.0.2.1", 4, 0, 7320, 7324},  {"sync.exe", "", "192.0.2.1", 8, 0, 7320, 7327},
        {"sync.exe", "", "192.0.2.1", 16, 0, 7320, 7350}, {"sync.exe", "", "192.0.2.1", 32, 0, 7320},
        {"sync.exe", "", "192.0.2.1", 64, 0, 7260}};
    AppMinutes bins;
    accumulateApps(bins, batch, rules, 7500, accounts, networks);
    assert(bins.size() == 4);
    const auto& firstMinute = bins.at({7320, first}).apps.at("sync.exe");
    assert(firstMinute.rx == 14 && firstMinute.excluded == 4);
    assert(bins.at({7320, second}).apps.at("sync.exe").excluded == 1);
    assert(bins.at({7320, {}}).apps.at("sync.exe").counted() == 48);
    assert(bins.at({7260, first}).apps.at("sync.exe").excluded == 64);

    auto dns = exclusions("*@dualog.pc");
    dns[0].resolved = {"192.0.2.1"};
    dns[0].resolvedNetwork = wifi;
    AppMinute scoped;
    scoped.add(batch, dns, networks);
    assert(scoped.apps.at("sync.exe").excluded == 1 + 2 + 16);
    AppMinute unbound;
    unbound.add(batch, dns);
    assert(unbound.apps.at("sync.exe").excluded == 0);
    dns[0].resolvedNetwork.clear();
    AppMinute noId;
    noId.add(batch, dns, networks);
    assert(noId.apps.at("sync.exe").excluded == 8 + 32);
    networks.observe(7370, {lan, {}});
    assert(networks.at(7369, 1).key == wifi && networks.at(7370, 1).key.empty() &&
           networks.at(7371, 1).key == lan);
    networks.observe(7380, {lan, {}});
    networks.observe(7390, {});
    assert(networks.at(7379, 1).key == lan && networks.at(7380, 1).key.empty() &&
           networks.at(7391, 1).key.empty());
    networks.observe(7350, {wifi, {}});
    assert(networks.at(7324, 1).key.empty() && networks.at(7351, 1).key == wifi);
}

static void localTraffic() {
    SubnetTimeline subnets;
    const LocalSubnets first{"same-guid", exclusions("*@10.12.24.0/21\n*@fd01:2:3:ab80::/57")};
    const LocalSubnets second{"same-guid", exclusions("*@192.168.7.0/24")};
    subnets.observe(598, first);
    subnets.observe(620, first);
    subnets.observe(625, second); // DHCP can change prefixes without a network GUID change.
    subnets.observe(640, second);
    subnets.observe(645, {}); // Lookup failed or the option was disabled.
    AppBatch batch;
    batch.flows = {
        {"sync.exe", "", "192.168.7.9", 1, 0, 600, 630},      {"sync.exe", "", "10.12.31.99", 0, 2, 600, 610},
        {"sync.exe", "", "fd01:2:3:abff::1", 4, 0, 600, 611}, {"sync.exe", "", "192.168.7.9", 8, 0, 600, 610},
        {"sync.exe", "", "10.12.31.99", 16, 0, 600, 630},     {"sync.exe", "", "10.12.31.99", 32, 0, 600, 622},
        {"sync.exe", "", "192.168.7.9", 64, 0, 600, 650},     {"sync.exe", "", "10.12.31.99", 128, 0, 600},
        {"sync.exe", "", "10.12.32.1", 256, 0, 600, 612}};
    AppMinutes samples;
    accumulateApps(samples, batch, monitoringExclusions("*@fd01:2:3:abff::1", true), 700, {}, {}, subnets);
    const auto& usage = samples.begin()->second.apps.at("sync.exe");
    assert(usage.excluded == 7 && usage.counted() == 504);
    AppMinute automatic;
    automatic.add(batch, monitoringExclusions("", true), {}, subnets);
    assert(automatic.apps.at("sync.exe").excluded == 7);
    AppMinute disabled;
    disabled.add(batch, monitoringExclusions("", false));
    assert(disabled.apps.at("sync.exe").counted() == 511);
}
static void startupAttribution() {
    const AppAccount owner{std::string(64, 'a'), "user"};
    const AppAccount other{std::string(64, 'b'), "other"};
    TrafficCheckpoint saved{};
    saved.session = 12;
    saved.utc = 90;
    saved.guid = "nic";
    saved.accountKey = owner.key;
    const auto rules = exclusions("local.exe|accounts=" + owner.key + "\nlocal.exe@192.0.2.1|accounts=" + owner.key);
    AppTimeline accounts, networks;
    accounts.select(119, {});
    networks.select(110, {"net", {}});
    AppBatch first;
    first.running = true;
    first.lost = 2;
    first.lostBuffers = 1;
    first.flows = {{"web.exe", "", "", 3064, 467, 60, 119}, {"local.exe", "", "192.0.2.1", 157, 50, 60, 119}};
    auto begin = [&] {
        StartupApps startup;
        startup.begin(119, saved, "nic", "net");
        assert(startup.waiting() && startup.valid(178, "net") && !startup.valid(179, "net"));
        assert(!startup.valid(118, "net") && !startup.valid(120, "other"));
        return startup;
    };
    auto startup = begin();
    AppMinutes minutes;
    startup.drain(minutes, first, rules, 119, accounts, networks, {});
    assert(minutes.empty());
    accounts.select(125, owner); // The UI observes sign-in after the server reading at 120.
    assert(startup.resolve(minutes, accounts, networks, {}, 125, owner, rules));
    const auto& result = minutes.at({60, owner});
    assert(minutes.size() == 1 && result.lost == 2 && result.buffers == 1);
    assert(result.apps.at("web.exe").counted() == 3531 && result.apps.at("local.exe").excluded == 207);
    AppBatch late;
    late.flows = {{"local.exe", "", "", 5, 0, 120, 125}, {"local.exe", "", "", 7, 0, 120, 126},
                  {"local.exe", "", "", 11, 0, 60, 118}, {"local.exe", "", "", 13, 0, 120, 0}};
    startup.drain(minutes, late, {}, 127, accounts, networks, {});
    assert(minutes.at({120, owner}).apps.at("local.exe").excluded == 5);
    assert(minutes.at({120, owner}).apps.at("local.exe").counted() == 7);
    assert(minutes.at({60, {}}).apps.at("local.exe").counted() == 11);
    assert(minutes.at({120, {}}).apps.at("local.exe").counted() == 13);
    AppBatch tail;
    tail.error = ERROR_CANCELLED;
    tail.flows.push_back({"web.exe", "", "", 21, 3, 120, 123});
    startup.drain(minutes, std::move(tail), {}, 128, accounts, networks, {});
    assert(minutes.at({120, owner}).apps.at("web.exe").counted() == 24);
    assert(!startup.resolve(minutes, accounts, networks, {}, 125, owner, rules));
    assert(minutes.at({60, owner}).apps.at("web.exe").counted() == 3531);
    for (int scenario = 0; scenario < 5; ++scenario) {
        auto failed = begin();
        AppMinutes fallback;
        failed.drain(fallback, first, rules, 119, {}, networks, {});
        if (scenario == 0)
            failed.resolve(fallback, {}, networks, {}); // stop or profile change
        else if (scenario == 1)
            assert(!failed.resolve(fallback, {}, networks, {}, 120, other));
        else {
            AppBatch trigger;
            trigger.waiting = scenario == 3;
            if (scenario == 4)
                trigger.flows.resize(8192, {"extra.exe", "", "", 1, 0, 120, 120});
            failed.drain(fallback, std::move(trigger), rules, scenario == 2 ? 179 : 120, {}, networks, {});
        }
        assert(!failed.waiting() && !failed.resolve(fallback, {}, networks, {}, 120, owner));
        const auto& unassigned = fallback.at({60, {}});
        assert(unassigned.apps.at("web.exe").counted() + unassigned.apps.at("local.exe").counted() == 3738);
        assert(unassigned.lost == 2 && unassigned.buffers == 1 && !fallback.contains({60, owner}));
        if (scenario == 4)
            assert(fallback.at({120, {}}).apps.at("extra.exe").counted() == 8192);
    }
}
int main() {
    startupAttribution();
    localTraffic();
    scopedExclusions();
    {
        AppBatch batch;
        for (auto ip : {"239.255.255.250", "224.0.0.251", "224.0.0.252", "ff02::c", "ff02::fb", "ff05::1:3",
                        "255.255.255.255", "169.254.12.34", "fe80::1", "192.0.2.1", "2001:db8::1", "240.0.0.1"})
            batch.flows.push_back({"client.exe", "", ip, 0, 10});
        AppMinute on, off;
        on.add(batch, monitoringExclusions("*@239.255.255.250", true));
        off.add(batch, monitoringExclusions("*@239.255.255.250", false));
        assert(on.apps.at("client.exe").excluded == 90 && on.apps.at("client.exe").counted() == 30);
        assert(off.apps.at("client.exe").excluded == 10 && off.apps.at("client.exe").counted() == 110);
    }
    auto rules = exclusions(" Outlook.exe@192.0.2.0/25\r\nUpdater.EXE\n*@2001:db8::/32\n");
    for (auto bad :
         {"*", "outlook", "x.exe@", "foo.exe@1.2.3.4/33", "foo.exe@1.2.3.4/0", "*@127.0.0.1/m", "c:\\x.exe"}) {
        try {
            exclusions(bad);
            assert(false);
        } catch (const std::invalid_argument&) {
        }
    }
    for (auto bad :
         {"example", "10.0.0.500", "a..example", "-bad.example", "bad-.example", "https://dualog.pc",
          "dualog.pc:80", "*.pc", "dualog.pc/24", "name.local.", "example.local/path", "name example.pc"}) {
        try {
            exclusions(std::string("*@") + bad);
            assert(false);
        } catch (const std::invalid_argument&) {
        }
    }
    auto domain = exclusions("Sync.EXE@DUALOG.PC").at(0);
    assert(domain.host == "dualog.pc" && !domain.matches("sync.exe", "192.0.2.10"));
    domain.resolved = {"192.0.2.10", "2001:db8::1"};
    assert(domain.matches("sync.exe", "192.0.2.10") && domain.matches("sync.exe", "2001:db8::1"));
    assert(!domain.matches("other.exe", "192.0.2.10") && !domain.matches("sync.exe", "192.0.2.11"));
    domain.resolved = {"192.0.2.11"};
    assert(!domain.matches("sync.exe", "192.0.2.10") && domain.matches("sync.exe", "192.0.2.11"));
    AppBatch mail;
    mail.flows = {{"outlook.exe", "", "192.0.2.10", 10, 2},
                  {"outlook.exe", "", "192.0.2.11", 3, 4},
                  {"other.exe", "", "192.0.2.10", 5, 6},
                  {"other.exe", "", "192.0.2.11", 7, 8}};
    auto checkRules = [&](const std::string& text, uint64_t outlook, uint64_t other) {
        auto filters = exclusions(text);
        for (auto& rule : filters)
            if (rule.host == "dualog.pc")
                rule.resolved = {"192.0.2.10"};
        AppMinute sample;
        sample.add(mail, filters);
        assert(sample.apps.at("outlook.exe").counted() == outlook &&
               sample.apps.at("other.exe").counted() == other);
    };
    checkRules("outlook.exe", 0, 26);
    checkRules("outlook.exe@dualog.pc", 7, 26);
    checkRules("*@dualog.pc", 7, 15);
    checkRules("outlook.exe\noutlook.exe@dualog.pc\n*@dualog.pc", 0, 15);
    AppBatch services;
    services.flows = {{"svchost.exe:DoSvc", "", "192.0.2.1", 100, 2},
                      {"svchost.exe:DoSvc", "", "192.0.2.2", 70, 3},
                      {"svchost.exe:wuauserv", "", "192.0.2.1", 5, 2},
                      {"svchost.exe", "", "192.0.2.3", 4, 2}};
    AppMinute grouped;
    grouped.utc = 7200;
    grouped.add(services, exclusions("svchost.exe@192.0.2.1\n*@192.0.2.1"));
    assert(grouped.apps.size() == 3 && grouped.apps.at("svchost.exe:DoSvc").counted() == 73);
    assert(grouped.apps.at("svchost.exe:wuauserv").excluded == 7);
    assert(grouped.apps.at("svchost.exe").counted() == 6);
    AppMinute hidden;
    hidden.add(services, exclusions("SVCHOST.EXE"));
    for (auto& [key, value] : hidden.apps)
        assert(!value.counted());
    AppMinute m;
    m.utc = 3600;
    AppBatch b;
    b.flows = {{"OUTLOOK.exe", "", "192.0.2.127", 10, 2},
               {"outlook.exe", "", "192.0.2.128", 50, 5},
               {"Updater.exe", "", "1.1.1.1", 0, 3},
               {"", "", "2001:db8::123", 77, 4},
               {"", "", "2001:db9::1", 12, 4}};
    m.add(b, rules);
    assert(m.apps.size() == 3 && m.apps.at("outlook.exe").counted() == 55);
    assert(m.apps.at("").counted() == 16 && m.apps.at("updater.exe").counted() == 0);
    AppMinutes bins;
    auto delayed = b;
    delayed.flows.front().minuteUtc = 3540;
    accumulateApps(bins, std::move(delayed), rules, 3603);
    assert(bins.size() == 2 && bins.at({3540, {}}).apps.at("outlook.exe").excluded == 12 &&
           bins.at({3600, {}}).apps.at("outlook.exe").counted() == 55);
    auto dir = fs::temp_directory_path() / ("apps-test-" + std::to_string(GetCurrentProcessId()));
    assert(fs::create_directory(dir));
    {
        TrafficWriter writer(dir, true);
        writer.enqueue(m.encode("adapter"));
        m.utc = 7320;
        b.lostBuffers = 1;
        m.add(b, rules);
        writer.enqueue(m.encode("adapter"));
        writer.enqueue(m.encode("adapter"));
        TrafficRow sample(32);
        sample[0] = utcTime(7400);
        sample[1] = "Sample";
        sample[8] = "5.2";
        sample[19] = "1.02";
        writer.enqueue(appComparison(sample));
        writer.finish();
        assert(!writer.takeError());
    }
    auto day = readApps(dir, {});
    assert(day.bars[1] == 71 && day.bars[2] == 284 && !day.known[0] && day.incomplete);
    auto a = day.totals.at("outlook.exe");
    assert(a.peak == 220 && a.peakUtc == 7320 && a.counted() == 275 && a.excluded == 60);
    assert(day.adapterKnown && day.quotaKnown && day.adapterMB == 1.02 && day.quotaMB == 5.2);
    auto hour = readApps(dir, {0, 0, 0, 24, 1});
    assert(hour.totals.at("outlook.exe").counted() == 55 && !hour.quotaKnown);
    // Existing installations have no account or label field.
    {
        std::ofstream legacy(dir / "app-use-1970-01-01.jsonl", std::ios::app | std::ios::binary);
        legacy << R"({"minute":7320,"lost":0,"buffers":0,"apps":{"old.exe":[1,2,0]}})" << '\n';
        legacy << R"({"sample":"1970-01-01T02:02:00Z","adapterMB":"2","quotaMB":"3"})" << '\n';
    }
    const AppAccount first{"ship-A", "first"}, second{"ship-B", "second"};
    AppTimeline timeline;
    timeline.select(7000, first);
    timeline.select(7330, second);
    timeline.select(7334, second);
    assert(timeline.at(7334, 1) == second && timeline.at(7330, 1).key.empty());
    TrafficRow comparison(34);
    comparison[1] = "Sample";
    comparison[19] = "2";
    comparison[8] = "4";
    comparison[21] = "60";
    auto mixed = splitComparison(comparison, second, timeline, 7350);
    assert(mixed.size() == 2 && mixed[0].second.key.empty() && mixed[0].first[8].empty() &&
           mixed[0].first[19] == "2" && mixed[1].first[19].empty() && mixed[1].first[8] == "4" &&
           mixed[1].second == second);
    auto stable = splitComparison(comparison, second, timeline, 7400);
    assert(stable.size() == 1 && stable[0].first == comparison && stable[0].second == second);
    AppBatch late;
    late.flows = {{"app.exe", "", "", 11, 0, 7320, 7329},
                  {"app.exe", "", "", 12, 0, 7320, 7330},
                  {"app.exe", "", "", 13, 0, 7320, 7331},
                  {"app.exe", "", "", 14, 0, 7320},
                  {"app.exe", "", "", 15, 0, 7260}};
    late.flows.push_back({hotspotKey, "", "", 101, 31, 7320, 7329});
    late.flows.push_back({hotspotLocalKey, "", "", 41, 9, 7320, 7329});
    late.flows.push_back({hotspotKey, "", "", 20, 8, 7320, 7331});
    late.flows.push_back({hotspotKey, "", "", 7, 2, 7320, 7330});
    AppMinutes split;
    accumulateApps(split, std::move(late), rules, 7400, timeline);
    assert(split.size() == 4);
    {
        TrafficWriter writer(dir, true);
        for (const auto& [stamp, minute] : split) {
            auto row = minute.encode("adapter");
            assert(row.at(1).find(hotspotKey) == std::string::npos);
            assert((row.at(1).find("\"hotspot\"") != std::string::npos) == minute.apps.contains(hotspotKey));
            writer.enqueue(std::move(row));
        }
        TrafficRow sample(32);
        sample[0] = utcTime(7400);
        sample[1] = "Sample";
        sample[8] = "4";
        sample[19] = "2";
        writer.enqueue(appComparison(sample, first));
        sample[8] = "9";
        sample[19] = "6";
        writer.enqueue(appComparison(sample, second));
        writer.finish();
        assert(!writer.takeError());
    }
    auto one = readApps(dir, {}, first.key);
    auto two = readApps(dir, {0, 0, 0, 24, 2}, second.key);
    auto unknown = readApps(dir, {}, std::string{});
    auto all = readApps(dir, {});
    assert(one.accounts.size() == 3 && one.accounts.at(second.key) == second.label);
    assert(one.bars[2] == 158 && one.countedBytes() == 158 && one.totals.at("app.exe").peak == 15 && !one.incomplete);
    assert(two.bars[2] == 41 && two.countedBytes() == 41 && two.totals.size() == 1 && !two.known[1]);
    assert(one.adapterMB == 2 && one.quotaMB == 4 && two.adapterMB == 6 && two.quotaMB == 9);
    assert(unknown.totals.at("old.exe").counted() == 3 && unknown.adapterMB == 3.02 && unknown.quotaMB == 8.2);
    assert(unknown.totals.at("app.exe").counted() == 26 && unknown.incomplete);
    auto combined = readApps(dir, {0, 1}, first.key);
    assert(combined.countedBytes() == 158 && combined.bars[0] == 158);
    assert(readApps(dir, {0, 0, 0, 24, 1}, first.key).countedBytes() == 0);
    assert(one.hotspot && one.hotspot->counted() == 132 && one.hotspot->excluded == 50);
    assert(two.hotspot && two.hotspot->counted() == 28);
    assert(unknown.hotspot && unknown.hotspot->counted() == 9);
    assert(all.hotspot && all.hotspot->rx == 169 && all.hotspot->tx == 50 &&
           all.hotspot->peak == 169 && all.hotspot->peakUtc == 7320 && !all.totals.contains(hotspotKey));
    assert(all.totals.at("app.exe").counted() == 65 && all.totals.at("app.exe").peak == 50);
    auto partial = readApps(dir, {0, 0, 1, 2});
    assert(partial.bars[0] == 71 && !partial.incomplete && !partial.adapterKnown && !partial.quotaKnown);
    auto hours = readApps(dir, {0, 0, 1, 3}, first.key);
    assert(hours.bars[1] == 158 && hours.countedBytes() == 158 && hours.quotaMB == 4 && hours.adapterMB == 2);
    {
        TrafficWriter writer(dir, true);
        writer.enqueue(grouped.encode("adapter"));
        writer.finish();
        assert(!writer.takeError());
        auto saved = readApps(dir, {});
        assert(saved.bars[2] == all.bars[2] + 79);
        assert(saved.totals.at("svchost.exe:DoSvc").excluded == 102);
    }
    constexpr Id lastDay = 1735603200; // 2024-12-31 UTC
    {
        TrafficWriter writer(dir, true);
        AppMinute minute;
        minute.account = first;
        minute.apps["a.exe"].rx = 50;
        minute.utc = lastDay + 23 * 3600;
        writer.enqueue(minute.encode("adapter"));
        minute.utc = lastDay + 86400;
        minute.apps["a.exe"].rx = 70;
        writer.enqueue(minute.encode("adapter"));
        minute.utc += 2 * 86400;
        minute.apps.clear();
        writer.enqueue(minute.encode("adapter"));
        writer.finish();
        assert(!writer.takeError());
    }
    auto days = readApps(dir, {lastDay, 31}, first.key);
    assert(days.bars[0] == 50 && days.bars[1] == 70 && !days.known[2] && days.known[3] && !days.bars[3]);
    assert(days.totals.at("a.exe").counted() == 120 && days.totals.at("a.exe").peak == 70 &&
           days.totals.at("a.exe").peakUtc == lastDay + 86400);
    assert(readApps(dir, {lastDay, 0, 23, 24}).bars[0] == 50);
    assert(readApps(dir, {lastDay + 86400, 0, 0, 1}).bars[0] == 70);
    std::stop_source cancel;
    cancel.request_stop();
    assert(readApps(dir, {lastDay, 31}, {}, cancel.get_token()).totals.empty());
    std::ofstream(dir / "app-use-2025-01-02.jsonl") << "damaged";
    auto damaged = readApps(dir, {lastDay, 4});
    assert(damaged.incomplete && damaged.known[3] && damaged.bars[1] == 70);
    clearTrafficLogs(dir);
    // A damaged header does not establish ownership. Cleanup must leave this file alone.
    assert(fs::remove(dir / "app-use-2025-01-02.jsonl"));
    assert(fs::is_empty(dir));
    fs::remove(dir);
}
