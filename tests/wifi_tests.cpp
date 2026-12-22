#include "platform.h"
#include <iostream>
#include <stdexcept>
namespace quota {
std::vector<std::string> profileSsids(const wchar_t*, bool&);
}
int main(int argc, char** argv) {
    if ((argc == 2 || argc == 3) && std::string(argv[1]) == "--count") {
        auto list = quota::wifiProfiles(argc == 3 ? argv[2] : "");
        std::cout << "Saved networks: " << list.names.size() << " skipped: " << list.skipped
                  << " error: " << list.error << "\n";
        return list.error ? 1 : 0;
    }
    if (argc == 4 && std::string(argv[1]) == "--check-profile") {
        auto name = quota::wifiReconnectProfile(argv[2], argv[3]);
        std::cout << (name.empty() ? "No unique profile" : "Unique saved profile matched") << "\n";
        return name.empty() ? 1 : 0;
    }
    bool exact = false;
    const std::wstring start =
        LR"(<WLANProfile xmlns="http://www.microsoft.com/networking/WLAN/profile/v1"><name>Alias</name><SSIDConfig><SSID>)";
    const std::wstring end = L"</SSID></SSIDConfig></WLANProfile>";
    auto check = [&](const std::wstring& body, std::vector<std::string> expected) {
        auto actual = quota::profileSsids((start + body + end).c_str(), exact);
        if (actual != expected || exact != (expected.size() == 1)) {
            std::wcerr << L"Mismatch for synthetic XML " << body << L" count " << actual.size() << L"\n";
            return false;
        }
        return true;
    };
    if (!check(L"<name>A &amp; B</name>", {"A & B"}) ||
        !check(L"<hex>D0A2D0B5D181D182</hex><name>Alias</name>", {"Тест"}) ||
        !check(L"<name>Case</name></SSID><SSID><name>case</name>", {"Case", "case"}) ||
        !check(L"<hex>xyz</hex><name>Wrong</name>", {}) || !check(L"<hex>FFFF</hex>", {}) ||
        !check(L"<hex>0000</hex>", {}) || !check(L"", {}) ||
        !quota::profileSsids((L"<!DOCTYPE WLANProfile>" + start + L"<name>unsafe</name>" + end).c_str(), exact)
             .empty())
        return 1;
    quota::profileSsids((start + L"<name>A</name></SSID><SSID><hex>xx</hex>" + end).c_str(), exact);
    if (exact)
        return 1;
    quota::profileSsids((start + L"<name>A</name></SSID><SSIDPrefix><name>B</name></SSIDPrefix>"
                                 L"</SSIDConfig></WLANProfile>")
                            .c_str(),
                        exact);
    if (exact)
        return 1;
    std::cout << "Saved SSID tests passed\n";
}
