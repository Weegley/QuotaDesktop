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
    assert(bins.size() == 2 && bins.at(3540).apps.at("outlook.exe").excluded == 12 &&
           bins.at(3600).apps.at("outlook.exe").counted() == 55);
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
    auto day = readApps(dir, 0);
    assert(day.hourly[1] == 71 && day.hourly[2] == 284 && !day.known[0] && day.incomplete);
    auto a = day.totals.at("outlook.exe");
    assert(a.peak == 220 && a.peakUtc == 7320 && a.counted() == 275 && a.excluded == 60);
    assert(day.adapterKnown && day.quotaKnown && day.adapterMB == 1.02 && day.quotaMB == 5.2);
    auto hour = readApps(dir, 0, 1);
    assert(hour.totals.at("outlook.exe").counted() == 55 && !hour.quotaKnown);
    clearTrafficLogs(dir);
    assert(fs::is_empty(dir));
    fs::remove(dir);
}
