#include "app_details.h"
#include <windows.h>
#include <cassert>

int main() {
    using namespace quota;
    AppReport report;
    report.totals[""] = {};
    report.totals["..\\invalid.exe"] = {};
    report.totals["app_details_tests.exe"] = {};
    std::stop_source cancelled;
    cancelled.request_stop();
    assert(runningImages(report, cancelled.get_token()).empty());
    auto images = runningImages(report);
    assert(images.size() == 1);
    wchar_t path[32768]{};
    assert(GetModuleFileNameW(nullptr, path, 32768));
    const auto& matches = images.at("app_details_tests.exe");
    assert(!matches.empty());
    bool found = false;
    for (auto& image : matches) {
        if (!_wcsicmp(path, image.path.c_str())) {
            found = true;
            assert(image.title == L"Quota Desktop");
            assert(!image.version.empty());
        }
    }
    assert(found);
    assert(!revealImage(L"..\\invalid.exe"));
    assert(!revealImage(L"\\\\invalid\\path.exe"));
}
