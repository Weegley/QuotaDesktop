#include "settings.h"
#include "platform.h"
#include <windows.h>
#include <shlobj.h>
#include <nlohmann/json.hpp>
#include <fstream>
#include <algorithm>
#include <chrono>

namespace quota {
namespace fs = std::filesystem;
using json = nlohmann::json;
constexpr size_t maxSettingsBytes = 2 * 1024 * 1024;
NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE_WITH_DEFAULT(Automation, autoLogin, autoConnect, keepAlive, autoReconnect)
NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE_WITH_DEFAULT(SessionSettings, afterServer, afterReset, protectWallet, reserveMB,
                                                renewBefore, pollSeconds)
NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE_WITH_DEFAULT(LoginDraft, active, server, username, protectedPassword)
NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE_WITH_DEFAULT(MeteredState, adapter, network, profile, cost, source)
NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE_WITH_DEFAULT(Profile, draft, automation, flags, warning, name, server, username,
                                                encrypted, trusted, network, adapter, ssid, remember, keepWifi,
                                                loggedOut, disableKeepAlive, meterOriginal,
                                                autoMeter, meterNotify, meterRestored, verifiedAccountKey)
NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE_WITH_DEFAULT(WindowCenter, x, y, valid)
NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE_WITH_DEFAULT(DialogPlacement, x, y, width, height, dpi)
NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE_WITH_DEFAULT(Preferences, profiles, active, language, unit, tray, frequency,
                                                autoProfile, disconnectOnSleep, compact, pin, startup, startHidden, minimizeToTray,
                                                closeToTray, logFile, notify, notifications, checked, center,
                                                thresholds, colors, hideUpdateDialog, availableVersion,
                                                resumeVersion, resumeTab, resumeSettings, trafficLog, notifyDevices,
                                                whitelists, appLog, appRules, excludeLocalServiceTraffic, dialogs)

fs::path configPath() {
#ifdef QUOTA_GUI_UPGRADE_TEST
    return fs::current_path() / L"fixture-settings.json";
#else
    PWSTR dir = nullptr;
    if (FAILED(SHGetKnownFolderPath(FOLDERID_LocalAppData, 0, nullptr, &dir)))
        throw std::runtime_error("LocalAppData");
    fs::path path(dir);
    CoTaskMemFree(dir);
    return path / L"QuotaDesktop" / L"settings.json";
#endif
}
fs::path logPath() {
    return configPath().parent_path() / L"quota.log";
}
fs::path trafficLogDirectory() {
    return configPath().parent_path() / L"TrafficLogs";
}
Preferences loadSettings(const fs::path& path) {
    if (!fs::exists(path))
        return {};
    if (fs::file_size(path) > maxSettingsBytes)
        throw std::runtime_error("Settings too large");
    const auto data = json::parse(std::ifstream(path));
    auto p = data.get<Preferences>();
    for (auto& [account, entries] : p.whitelists) {
        Whitelist normalized;
        for (auto& [address, description] : entries) {
            const auto ip = normalizeIp(address);
            if (!ip.empty())
                normalized.try_emplace(ip, std::move(description));
        }
        entries = std::move(normalized);
    }
    std::erase_if(p.whitelists, [](const auto& item) { return item.first.empty() || item.second.empty(); });
    // Upgrade the last visible mode from builds that stored two outer rectangles.
    if (!p.center.valid) {
        for (auto key : {p.compact ? "mini" : "full", p.compact ? "full" : "mini"}) {
            auto box = data.find(key);
            if (box == data.end() || !box->is_object())
                continue;
            int w = box->value("w", 0), h = box->value("h", 0);
            if (w <= 0 || h <= 0)
                continue;
            auto x = static_cast<long long>(box->value("x", 0)) + w / 2;
            auto y = static_cast<long long>(box->value("y", 0)) + h / 2;
            if (x > INT_MAX || y > INT_MAX)
                continue;
            p.center = {int(x), int(y), true};
            break;
        }
    }
    if (p.profiles.empty() || p.profiles.size() > 100 || p.active < 0 || size_t(p.active) >= p.profiles.size() ||
        p.language < 0 || p.language > 2 || p.tray < 0 || p.tray > 3 || p.unit < 0 || p.unit > 2 ||
        (p.frequency != 0 && p.frequency != 1 && p.frequency != 7 && p.frequency != 30))
        throw std::runtime_error("Invalid settings");
    if (p.thresholds[0] <= 0 || p.thresholds[0] >= p.thresholds[1] || p.thresholds[1] >= p.thresholds[2] ||
        p.thresholds[2] >= 100)
        p.thresholds = {25, 50, 75};
    for (size_t i = 0; i < p.colors.size(); ++i) {
        auto& c = p.colors[i];
        if (c.size() != 7 || c[0] != '#' || c.find_first_not_of("0123456789abcdefABCDEF", 1) != std::string::npos)
            c = Preferences{}.colors[i];
    }
    // Builds starting with 1.0.5 stored session options and alerts globally. Their
    // values applied to every profile, even when stale profile fields existed.
    const auto profiles = data.find("profiles");
    if (!data.contains("disconnectOnSleep") && profiles != data.end())
        p.disconnectOnSleep = profiles->at(p.active).value("disconnectOnSleep", false);
    const auto shared = data.find("flags");
    const auto empty = json::object();
    for (size_t i = 0; i < p.profiles.size(); ++i) {
        auto& f = p.profiles[i];
        const auto& saved = profiles == data.end() ? empty : profiles->at(i);
        if (shared != data.end())
            f.flags = shared->get<SessionSettings>();
        f.warning = data.value("warning", f.warning);
        // Before 1.0.5, automation and credential consent lived in each
        // profile's flags. Only 1.0.5–1.0.7 shared the automation switches.
        if (!saved.contains("automation"))
            f.automation = (shared != data.end() ? data : saved).value("flags", Automation{});
        if (!saved.contains("remember") && saved.contains("flags"))
            f.remember = saved.at("flags").value("remember", true);
        f.warning = std::max(0, f.warning);
        f.flags.reserveMB = std::max(0, f.flags.reserveMB);
        f.flags.renewBefore = std::clamp(f.flags.renewBefore, 5, 3600);
        f.flags.pollSeconds = std::clamp(f.flags.pollSeconds, 5, 120);
        if (!f.remember) {
            f.draft = {};
            f.verifiedAccountKey.clear();
            f.username.clear();
            f.encrypted.clear();
        }
        if (f.meterOriginal.adapter.empty() || f.meterOriginal.network.empty())
            f.autoMeter = false;
        if (f.adapter.empty() || f.ssid.empty())
            f.keepWifi = false;
    }
    return p;
}
void saveSettings(const Preferences& prefs, const fs::path& path) {
    fs::create_directories(path.parent_path());
    auto tmp = path;
    tmp += L".tmp";
    auto clean = prefs;
    for (auto& f : clean.profiles)
        if (!f.remember) {
            f.draft = {};
            f.verifiedAccountKey.clear();
            f.username.clear();
            f.encrypted.clear();
        }
    // Never replace a working configuration with one too large to load on the next launch.
    const auto encoded = json(clean).dump(2);
    if (encoded.size() > maxSettingsBytes)
        throw std::runtime_error("Settings too large");
    std::ofstream out;
    out.exceptions(std::ios::failbit | std::ios::badbit);
    out.open(tmp, std::ios::binary | std::ios::trunc);
    out << encoded;
    out.close();
    if (!MoveFileExW(tmp.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH))
        throw std::runtime_error("Cannot store settings");
}
static fs::path rotated(const fs::path& p, int i) {
    return i ? p.parent_path() / ("quota." + std::to_string(i) + ".log") : p;
}
void clearLogs(const fs::path& path) {
    for (int i = 0; i < 3; ++i)
        fs::remove(rotated(path, i));
}
void appendLog(const fs::path& path, const std::string& line) {
    fs::create_directories(path.parent_path());
    // Rotate by UTC day so even busy DEBUG logs retain the previous full day across restarts.
    using std::chrono::days;
    using std::chrono::floor;
    if (fs::exists(path) && floor<days>(fs::last_write_time(path)) < floor<days>(fs::file_time_type::clock::now())) {
        fs::remove(rotated(path, 2));
        for (int i = 1; i >= 0; --i)
            if (fs::exists(rotated(path, i)))
                fs::rename(rotated(path, i), rotated(path, i + 1));
    }
    std::ofstream out(path, std::ios::app | std::ios::binary);
    if (!(out << line << "\r\n"))
        throw std::runtime_error("Log unavailable");
}
void Profile::setAccount(const std::string& address, const std::string& login) {
    // A saved password belongs to the login. Trust belongs to the verified endpoint.
    if (!remember || username != login)
        encrypted.clear();
    if (server != address || username != login) {
        verifiedAccountKey.clear();
        trusted.clear();
        network.clear();
        loggedOut = true;
    }
    server = address;
    username = login;
}

Profile copyProfile(const Profile& source, std::string name) {
    Profile copy = source;
    copy.name = std::move(name);
    copy.draft = {};
    copy.autoMeter = false;
    copy.meterOriginal = {};
    copy.meterRestored = 0;
    if (!copy.remember)
        copy.encrypted.clear();
    // Never transfer a session or authorize an unverified target network.
    copy.network.clear();
    copy.verifiedAccountKey.clear();
    copy.trusted.clear();
    copy.paused = copy.manualLogout = copy.loggedOut = false;
    copy.pausedSession = 0;
    return copy;
}

int matchNetwork(const Preferences& p, const std::vector<Adapter>& nets, bool activeSignedIn) {
    if (!p.autoProfile || p.profiles.at(p.active).loginBlocked() || p.profiles.at(p.active).draft.active)
        return -1;
    int best = 0, choice = -1;
    for (size_t i = 0; i < p.profiles.size(); ++i) {
        const auto& f = p.profiles[i];
        // A new copy must be explicitly confirmed before it becomes eligible.
        if (f.trusted.empty() || f.network.empty() || f.loginBlocked() || f.draft.active ||
            ((int(i) != p.active || !activeSignedIn) &&
             (!f.automation.autoLogin || !f.remember || f.encrypted.empty())))
            continue;
        int score = 0;
        for (const auto& net : nets) {
            if (net.ip.empty() || net.ip == "0.0.0.0" || net.ip.starts_with("169.254.") ||
                (!f.adapter.empty() && net.id != f.adapter))
                continue;
            if (f.adapter.empty() && f.ssid.empty() && !f.network.starts_with(net.id + "|"))
                continue;
            if (net.ethernet && f.ssid.empty())
                score = f.adapter.empty() ? 5 : 6;
            else if (net.wifi && (f.ssid.empty() || net.ssid == f.ssid))
                score = std::max(score, (f.ssid.empty() ? 1 : 3) + int(!f.adapter.empty()));
        }
        if (score > best) {
            best = score;
            choice = int(i);
        } else if (score == best)
            choice = -1;
    }
    return choice;
}
void settingsTests() {
    auto check = [](bool b) {
        if (!b)
            throw std::runtime_error("Settings self-test");
    };
    auto dir = fs::temp_directory_path() /
               (L"qd-test-" + std::to_wstring(GetCurrentProcessId()) + L"-" + std::to_wstring(GetTickCount64()));
    check(fs::create_directory(dir));
    auto file = dir / "test.json";
    std::ofstream(file)
        << R"({"toTray":true,"compact":true,"mini":{"x":-910,"y":20,"w":420,"h":250},"full":{"x":0,"y":10,"w":600,"h":500}})";
    auto migrated = loadSettings(file);
    check(migrated.center.valid && migrated.center.x == -700 && migrated.center.y == 145);
    check(!migrated.appLog && !migrated.current().autoMeter);
    check(migrated.excludeLocalServiceTraffic);
    auto watch = migrated;
    watch.excludeLocalServiceTraffic = false;
    watch.appLog = watch.trafficLog = watch.current().autoMeter = true;
    watch.current().verifiedAccountKey = std::string(64, 'a');
    watch.appRules = "outlook.exe@192.0.2.1|accounts=" + watch.current().verifiedAccountKey;
    watch.current().meterOriginal = {"guid","network","profile",1,2};
    watch.current().meterRestored = 77;
    saveSettings(watch,file);
    auto loadedWatch = loadSettings(file);
    check(!loadedWatch.excludeLocalServiceTraffic);
    check(loadedWatch.appLog && loadedWatch.appRules == watch.appRules && loadedWatch.current().autoMeter &&
          loadedWatch.current().meterOriginal == watch.current().meterOriginal && loadedWatch.current().meterRestored == 77);
    check(loadedWatch.current().verifiedAccountKey == watch.current().verifiedAccountKey);
    auto cloned = copyProfile(loadedWatch.current(),"copy");
    check(cloned.verifiedAccountKey.empty());
    loadedWatch.current().setAccount("dualog.pc", "second");
    check(loadedWatch.current().verifiedAccountKey.empty());
    check(!cloned.autoMeter && cloned.meterOriginal.adapter.empty() && !cloned.meterRestored);
    check(!migrated.trafficLog && !migrated.notifyDevices && migrated.whitelists.empty());
    std::ofstream(file) << R"({"whitelists":{"a":{"192.0.2.1":"Мостик","192.0.2.1/24":"bad",
        "2001:0db8::1":"","2001:db8::1":""},"b":{"192.0.2.1":"Captain's laptop"}}})";
    auto monitor = loadSettings(file);
    check(monitor.whitelists.at("a") == Whitelist{{"192.0.2.1", "Мостик"}, {"2001:db8::1", ""}});
    check(monitor.whitelists.at("b").at("192.0.2.1") == "Captain's laptop");
    for (int flags = 0; flags < 4; ++flags) {
        monitor.trafficLog = (flags & 1) != 0;
        monitor.notifyDevices = (flags & 2) != 0;
        saveSettings(monitor, file);
        const auto restored = loadSettings(file);
        check(restored.trafficLog == monitor.trafficLog && restored.notifyDevices == monitor.notifyDevices &&
              restored.whitelists == monitor.whitelists);
    }
    monitor.whitelists.at("a").at("192.0.2.1").assign(maxSettingsBytes, 'x');
    bool rejected = false;
    try {
        saveSettings(monitor, file);
    } catch (const std::runtime_error&) {
        rejected = true;
    }
    check(rejected && loadSettings(file).whitelists.at("a").at("192.0.2.1") == "Мостик");
    Preferences p;
    check(migrated.minimizeToTray && !migrated.closeToTray && migrated.current().warning == 100 &&
          json(migrated.current().flags) == json(SessionSettings{}));

    std::ofstream(file) << R"({"active":1,"profiles":[{},{"disconnectOnSleep":true}]})";
    auto sleepPrefs = loadSettings(file);
    check(sleepPrefs.disconnectOnSleep && !json(sleepPrefs)["profiles"][1].contains("disconnectOnSleep"));
    std::ofstream(file) << R"({"disconnectOnSleep":false,"profiles":[{"disconnectOnSleep":true}]})";
    check(!loadSettings(file).disconnectOnSleep);

    // Pre-1.0.5: one profile must never inherit the active account's choices.
    std::ofstream(file) << R"({"active":1,"profiles":[
        {"flags":{"remember":false,"autoLogin":true,"autoConnect":true,"afterServer":true,"reserveMB":-5,
                  "renewBefore":4000,"pollSeconds":121},"warning":-1,"username":"old","encrypted":"discard"},
        {"flags":{"remember":true,"autoLogin":false,"autoConnect":false,"reserveMB":77,"renewBefore":2,
                  "pollSeconds":2},"warning":42,"username":"saved","encrypted":"retain"}]})";
    auto legacy = loadSettings(file);
    const auto& first = legacy.profiles[0];
    check(first.automation.autoLogin && first.automation.autoConnect && first.flags.afterServer &&
          first.flags.reserveMB == 0 && first.flags.renewBefore == 3600 && first.flags.pollSeconds == 120 &&
          first.warning == 0 && !first.remember && first.username.empty() && first.encrypted.empty());
    check(!legacy.current().automation.autoLogin && !legacy.current().automation.autoConnect &&
          !legacy.current().flags.afterServer && legacy.current().flags.reserveMB == 77 &&
          legacy.current().flags.renewBefore == 5 && legacy.current().flags.pollSeconds == 5 &&
          legacy.current().warning == 42 && legacy.current().remember && legacy.current().username == "saved" &&
          legacy.current().encrypted == "retain");
    check(!legacy.current().disableKeepAlive);
    check(!legacy.disconnectOnSleep);
    check(!legacy.hideUpdateDialog && legacy.availableVersion.empty());
    legacy.hideUpdateDialog = true;
    legacy.availableVersion = "1.2.3.4";
    legacy.resumeVersion = "1.2.3.4";
    legacy.resumeTab = 4;
    legacy.resumeSettings = 2;
    legacy.active = 0;
    saveSettings(legacy, file);
    const auto stored = json::parse(std::ifstream(file));
    check(!stored.contains("flags") && !stored.contains("warning"));
    for (const auto& profile : stored.at("profiles"))
        check(profile.contains("warning") && profile.contains("flags") &&
              !profile.at("flags").contains("remember") && !profile.at("flags").contains("autoLogin"));
    auto separate = loadSettings(file);
    check(separate.resumeVersion == "1.2.3.4" && separate.resumeTab == 4 && separate.resumeSettings == 2);
    check(separate.hideUpdateDialog && separate.availableVersion == "1.2.3.4");
    check(separate.current().warning == 0 && separate.current().flags.afterServer &&
          !separate.current().remember && separate.profiles[1].warning == 42 &&
          separate.profiles[1].flags.reserveMB == 77 && !separate.profiles[1].automation.autoLogin &&
          separate.profiles[1].encrypted == "retain");

    // 1.0.5–1.0.7 shared both automation and session options.
    std::ofstream(file) << R"({"flags":{"autoLogin":false,"autoConnect":true,"keepAlive":false,
        "autoReconnect":false,"afterServer":true,"afterReset":false,"protectWallet":false,
        "reserveMB":35,"renewBefore":80,"pollSeconds":29},"warning":123,"profiles":[{},{}]})";
    auto shared = loadSettings(file);
    for (const auto& f : shared.profiles)
        check(f.automation == Automation{false, true, false, false} && f.flags.afterServer &&
              !f.flags.afterReset && !f.flags.protectWallet && f.flags.reserveMB == 35 &&
              f.flags.renewBefore == 80 && f.flags.pollSeconds == 29 && f.warning == 123);
    shared.current().automation.keepAlive = true;
    shared.current().flags.protectWallet = true;
    shared.current().warning = 999;
    saveSettings(shared, file);
    auto edited = loadSettings(file);
    check(edited.current().automation.keepAlive && edited.current().flags.protectWallet &&
          edited.current().warning == 999 && !edited.profiles[1].automation.keepAlive &&
          !edited.profiles[1].flags.protectWallet && edited.profiles[1].warning == 123);
    auto copy = copyProfile(edited.current(), "copy");
    check(copy.warning == 999 && json(copy.flags) == json(edited.current().flags) &&
          copy.automation == edited.current().automation);

    // 1.0.8 and later shared session options but had separate automation.
    std::ofstream(file) << R"({"flags":{"reserveMB":64,"pollSeconds":90},"warning":88,"profiles":[
        {"automation":{"autoLogin":false},"remember":false,"flags":{"reserveMB":1,"remember":true},"warning":1},
        {"automation":{"autoLogin":true},"encrypted":"retain"}]})";
    auto split = loadSettings(file);
    check(!split.current().automation.autoLogin && !split.current().remember &&
          split.profiles[1].automation.autoLogin && split.profiles[1].encrypted == "retain");
    for (const auto& f : split.profiles)
        check(f.flags.reserveMB == 64 && f.flags.pollSeconds == 90 && f.warning == 88);
    for (bool minimize : {false, true}) {
        for (bool close : {false, true}) {
            p.minimizeToTray = minimize;
            p.closeToTray = close;
            saveSettings(p, file);
            auto saved = loadSettings(file);
            check(saved.minimizeToTray == minimize && saved.closeToTray == close);
        }
    }
    p.center = migrated.center;
    p.dialogs["monitor"] = {-900, 450, 910, 690, 144};
    p.dialogs["settings"] = {600, 320, 630, 510, 96};
    p.current().username = "test";
    p.current().ssid = "Сеть";
    p.current().trusted = "mock ship";
    p.current().network = "mock network";
    p.current().disableKeepAlive = true;
    p.disconnectOnSleep = true;
    p.current().automation.autoConnect = true;
    p.current().automation.autoLogin = true;
    p.current().manualLogout = true;
    check(p.current().loginBlocked());
    p.current().paused = true;
    p.current().pausedSession = 90000000001234;
    p.current().encrypted = protect("Test-не секрет");
    saveSettings(p, file);
    auto v = loadSettings(file);
    check(v.current().disableKeepAlive);
    check(v.disconnectOnSleep);
    check(v.center.valid && v.center.x == -700 && v.center.y == 145);
    check(v.dialogs == p.dialogs);
    check(!v.current().paused && !v.current().pausedSession && v.current().automation.autoConnect);
    check(!v.current().loginBlocked() && v.current().automation.autoLogin);
    check(unprotect(v.current().encrypted) == "Test-не секрет");
    {
        auto alias = v;
        auto& account = alias.current();
        account.setAccount("192.0.2.1", "test");
        check(account.encrypted == v.current().encrypted && account.trusted.empty() &&
              account.network.empty() && account.loginBlocked());
        saveSettings(alias, file);
        auto restoredAlias = loadSettings(file);
        auto& saved = restoredAlias.current();
        check(saved.server == "192.0.2.1" && unprotect(saved.encrypted) == "Test-не секрет" &&
              saved.loginBlocked() && saved.trusted.empty());
        saved.setAccount("dualog.pc", "test");
        check(saved.encrypted == v.current().encrypted);
        saved.setAccount("dualog.pc", "other");
        check(saved.encrypted.empty());
        account.remember = false;
        account.setAccount("dualog.pc", "test");
        check(account.encrypted.empty());
        saveSettings(v, file);
    }
    auto savedProfile = json::parse(std::ifstream(file));
    check(!savedProfile["profiles"][0].contains("paused") && !savedProfile["profiles"][0].contains("pausedSession"));
    savedProfile["profiles"][0]["paused"] = true; // Older builds saved this flag.
    std::ofstream(file) << savedProfile;
    check(!loadSettings(file).current().paused);
    savedProfile["profiles"][0]["loggedOut"] = true;
    std::ofstream(file) << savedProfile;
    check(loadSettings(file).current().loginBlocked());
    Adapter wifi{"wifi", "Wireless", "192.0.2.1", "Сеть", true};
    Adapter lan{"lan", "Ethernet", "198.51.100.2", "", false, true};
    check(matchNetwork(v, {wifi}) == 0);
    v.profiles.push_back(v.current());
    check(matchNetwork(v, {wifi}) == -1);
    v.profiles.pop_back();
    v.current().adapter = wifi.id;
    v.current().keepWifi = true;
    auto wired = copyProfile(v.current(), "LAN");
    check(wired.disableKeepAlive);
    check(wired.encrypted == v.current().encrypted && wired.trusted.empty() && wired.network.empty() &&
          !wired.paused && !wired.pausedSession && !wired.loggedOut && wired.keepWifi && wired.remember);
    wired.adapter = lan.id;
    wired.ssid.clear();
    wired.keepWifi = false;
    v.profiles.push_back(wired);
    check(matchNetwork(v, {lan, wifi}) == 0);
    v.profiles[1].trusted = "mock ship";
    v.profiles[1].network = "mock LAN";
    check(matchNetwork(v, {lan, wifi}) == 1 && matchNetwork(v, {wifi, lan}) == 1);
    check(matchNetwork(v, {wifi}) == 0 && matchNetwork(v, {lan}) == 1);
    check(v.current().adapter == "wifi" && v.current().ssid == "Сеть" && v.current().keepWifi);
    auto down = lan;
    down.ip.clear();
    check(matchNetwork(v, {down, wifi}) == 0);
    down.ip = "169.254.0.3";
    check(matchNetwork(v, {down, wifi}) == 0);
    wifi.ssid.clear();
    check(matchNetwork(v, {wifi}) == -1);
    v.current().ssid.clear();
    check(matchNetwork(v, {wifi}) == 0);
    v.current().adapter.clear();
    v.current().network = "wifi|192.0.2.10|example|";
    check(matchNetwork(v, {wifi}) == 0 && matchNetwork(v, {wifi, lan}) == 1);
    v.profiles[1].loggedOut = true;
    check(matchNetwork(v, {wifi, lan}) == 0);
    v.profiles[1].loggedOut = false;
    v.current().manualLogout = true;
    check(matchNetwork(v, {wifi, lan}) == -1);
    v.current().manualLogout = false;
    v.current().loggedOut = true;
    check(matchNetwork(v, {wifi, lan}) == -1);
    v.current().loggedOut = false;
    v.profiles[1].automation.autoLogin = false;
    check(matchNetwork(v, {wifi, lan}) == 0 && matchNetwork(v, {lan}) == -1);
    v.profiles[1].automation.autoLogin = true;
    v.profiles[1].remember = false;
    check(matchNetwork(v, {wifi, lan}) == 0);
    v.profiles[1].remember = true;
    v.active = 1;
    auto trust = v.current().trusted;
    v.current().trusted.clear();
    check(matchNetwork(v, {}) == -1 && matchNetwork(v, {wifi}) == 0);
    v.current().trusted = trust;
    v.current().automation.autoLogin = false;
    check(matchNetwork(v, {lan, wifi}) == 0 && matchNetwork(v, {lan, wifi}, true) == 1);
    v.current().automation.autoLogin = true;
    v.current().remember = false;
    check(matchNetwork(v, {lan, wifi}) == 0);
    v.current().remember = true;
    v.active = 0;
    v.autoProfile = false;
    check(matchNetwork(v, {lan, wifi}) == -1);
    v.autoProfile = true;
    v.profiles.push_back(v.profiles[1]);
    check(matchNetwork(v, {lan, wifi}) == -1);
    v.current().draft = {true, "draft.invalid", "pending-user", protect("pending-test-password")};
    saveSettings(v, file);
    auto restored = loadSettings(file);
    check(restored.current().draft.active && restored.current().draft.username == "pending-user" &&
          unprotect(restored.current().draft.protectedPassword) == "pending-test-password" &&
          matchNetwork(restored, {wifi}) == -1 && !copyProfile(restored.current(), "copy").draft.active);
    check(json::parse(std::ifstream(file)).dump().find("pending-test-password") == std::string::npos);
    v.current().remember = false;
    saveSettings(v, file);
    auto forgotten = loadSettings(file);
    check(!forgotten.current().draft.active && forgotten.current().draft.protectedPassword.empty() &&
          forgotten.current().encrypted.empty() && forgotten.current().username.empty());
    fs::remove(file);
    check(logPath() == configPath().parent_path() / "quota.log");
    check(trafficLogDirectory() == configPath().parent_path() / "TrafficLogs");
    auto log = dir / "quota.log";
    appendLog(log, std::string(2 * 1024 * 1024 - 2, 'X'));
    appendLog(log, "OK");
    check(fs::file_size(log) > 2 * 1024 * 1024);
    fs::last_write_time(log, fs::file_time_type::clock::now() - std::chrono::hours(25));
    appendLog(log, "Next day");
    check(fs::file_size(rotated(log, 1)) > 2 * 1024 * 1024 && fs::file_size(log) == 10);
    clearLogs(log);
    fs::remove(dir);
}
} // namespace quota
