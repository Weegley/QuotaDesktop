#include "app_usage.h"
#include <windows.h>
#include <cassert>
#include <fstream>
using namespace quota;
namespace fs = std::filesystem;
int main() {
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
    AppMinutes split;
    accumulateApps(split, std::move(late), rules, 7400, timeline);
    assert(split.size() == 4);
    {
        TrafficWriter writer(dir, true);
        for (const auto& [stamp, minute] : split)
            writer.enqueue(minute.encode("adapter"));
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
    assert(one.bars[2] == 26 && one.totals.at("app.exe").peak == 15 && !one.incomplete);
    assert(two.bars[2] == 13 && two.totals.size() == 1 && !two.known[1]);
    assert(one.adapterMB == 2 && one.quotaMB == 4 && two.adapterMB == 6 && two.quotaMB == 9);
    assert(unknown.totals.at("old.exe").counted() == 3 && unknown.adapterMB == 3.02 && unknown.quotaMB == 8.2);
    assert(unknown.totals.at("app.exe").counted() == 26 && unknown.incomplete);
    assert(all.totals.at("app.exe").counted() == 65 && all.totals.at("app.exe").peak == 50);
    auto partial = readApps(dir, {0, 0, 1, 2});
    assert(partial.bars[0] == 71 && !partial.incomplete && !partial.adapterKnown && !partial.quotaKnown);
    auto hours = readApps(dir, {0, 0, 1, 3}, first.key);
    assert(hours.bars[1] == 26 && hours.quotaMB == 4 && hours.adapterMB == 2);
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
