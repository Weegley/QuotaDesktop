#include <winsock2.h>
#include <windows.h>
#include <objbase.h>
#include "hotspot.h"
#include <ctime>
#include "app_usage.h"
#include <cassert>
#include <algorithm>
#include <iostream>
#include <string>
using namespace quota;
int main(int argc, char** argv) {
    using namespace hotspot_detail;
    if (argc == 1) {
        // Recreate the last MTA thread as on network loss/resume. A null GUID
        // cannot match the live adapter, so no packet capture is started.
        for (int i = 0; i < 8; ++i) {
            HotspotCapture capture(GUID{});
            Sleep(100);
            capture.stop();
        }
    }
    if (argc == 3 && std::string(argv[1]) == "--app-trace-helper") {
        std::string args = argv[2];
        return runAppTraceHelper(std::wstring(args.begin(), args.end()));
    }
    if (argc == 3 && std::string(argv[1]) == "--observe") {
        AppCollector capture;
        capture.start(argv[2], false);
        AppTimeline account;
        account.select(std::time(nullptr) - 10, {"test", "test"});
        AppMinutes minutes;
        uint64_t raw = 0, local = 0, lost = 0;
        for (int i = 0; i < 91; ++i) {
            Sleep(1000);
            if (i == 90)
                capture.stop();
            auto batch = capture.drain();
            if (batch.error) {
                std::cout << "error=" << batch.error << std::endl;
                return 2;
            }
            lost += batch.lost + batch.lostBuffers;
            for (auto& v : batch.flows) {
                if (v.app == hotspotKey)
                    raw += v.received + v.sent;
                if (v.app == hotspotLocalKey)
                    local += v.received + v.sent;
            }
            accumulateApps(minutes, std::move(batch), {}, std::time(nullptr), account);
            if (i % 15 == 0)
                std::cout << i << " external=" << raw << " local=" << local << " lost=" << lost << std::endl;
        }
        uint64_t rx = 0, tx = 0, excluded = 0, apps = 0;
        for (auto& [key, m] : minutes) {
            for (auto& [name, v] : m.apps) {
                if (name == hotspotKey) {
                    rx += v.rx;
                    tx += v.tx;
                    excluded += v.excluded;
                    std::cout << m.utc << " rx=" << v.rx << " tx=" << v.tx << " excluded=" << v.excluded
                              << " net=" << v.counted() << std::endl;
                    assert(m.account.key == "test");
                    assert(m.utc <= std::time(nullptr) && m.utc >= std::time(nullptr) - 180);
                } else
                    apps += v.counted();
            }
        }
        assert(rx + tx == raw + local && excluded == local);
        std::cout << "rx=" << rx << " tx=" << tx << " apps=" << apps << std::endl;
        return raw && !lost ? 0 : 3;
    }
    unsigned char metadata[40]{};
    uint64_t stamp = 116444736000000000ULL + 1199999999ULL;
    memcpy(metadata + 32, &stamp, sizeof(stamp));
    assert(packetSecond(metadata, 120) == 119);
    assert(!packetSecond(metadata, 200) && !packetSecond({metadata, 39}, 120));
    Link link{1, 2, 1, {2, 3}};
    unsigned char p[20]{0x45, 0, 5, 220};
    p[12] = 2;
    p[16] = 4;
    auto h = classify(p, link);
    assert(!h.download && h.bytes == 1500 && h.remote == 4);
    p[16] = 3;
    assert(!classify(p, link).bytes);
    p[12] = 4;
    assert(classify(p, link).download);
    for (unsigned qos : {0u, 2u}) {
        unsigned char wifi[54]{};
        wifi[0] = qos ? 0x88 : 8;
        auto llc = wifi + 24 + qos;
        llc[0] = llc[1] = 170;
        llc[2] = 3;
        llc[6] = 8;
        std::copy_n(p, 20, llc + 8);
        assert(frame(wifi, link, 2, 4, 1).bytes == 1500);
        assert(!frame(wifi, link, 2, 3, 1).bytes && !frame(wifi, link, 2, 4, 2).bytes);
        assert(!frame({wifi, 40}, link, 2, 4, 1).bytes);
        std::swap(llc[20], llc[24]);
        assert(frame(wifi, link, 2, 3, 1).bytes == 1500);
    }
    p[16] = 5;
    assert(!classify(p, link).bytes);
    assert(!remoteAddress(224) && !remoteAddress(127) && remoteAddress(8));
}
