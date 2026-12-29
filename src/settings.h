#pragma once
#include "core.h"
#include "traffic.h"
#include "metered.h"
#include <array>
#include <filesystem>
#include <map>
#include <string>
#include <vector>

namespace quota {
struct LoginDraft {
    bool active = false;
    std::string server, username, protectedPassword;
};
struct Profile {
    MeteredState meterOriginal;
    bool autoMeter = false, meterNotify = true;
    Id meterRestored = 0;
    std::string verifiedAccountKey;
    LoginDraft draft;
    Automation automation;
    SessionSettings flags;
    int warning = 100;
    std::string name = "Default", server = "dualog.pc", username, encrypted, trusted, network, adapter, ssid;
    bool remember = true, keepWifi = false, loggedOut = false, disableKeepAlive = false;
    // Runtime only. A fresh process follows the profile's Auto connect setting.
    bool paused = false, manualLogout = false;
    Id pausedSession = 0;
    void setAccount(const std::string& address, const std::string& login);
    bool loginBlocked() const { return manualLogout || loggedOut; }
};
struct WindowCenter {
    int x = 0, y = 0;
    bool valid = false;
};
struct DialogPlacement {
    int x = 0, y = 0; // Centre in virtual desktop pixels, including negative coordinates.
    int width = 0, height = 0, dpi = 0;
    bool operator==(const DialogPlacement&) const = default;
};
struct Preferences {
    std::vector<Profile> profiles{Profile{}};
    int active = 0, language = 0, unit = 0, tray = 0, frequency = 1;
    bool autoProfile = true;
    bool disconnectOnSleep = false;
    bool hideUpdateDialog = false;
    std::string availableVersion;
    std::string resumeVersion;
    int resumeTab = -1, resumeSettings = -1;
    bool compact = false, pin = false, startup = false, startHidden = false, minimizeToTray = true,
         closeToTray = false, logFile = false, notify = true;
    int notifications = 0x3f7;
    bool trafficLog = false, notifyDevices = false, appLog = false;
    bool excludeLocalServiceTraffic = true;
    std::string appRules;
    std::map<std::string, Whitelist> whitelists;
    std::int64_t checked = 0;
    WindowCenter center;
    std::map<std::string, DialogPlacement> dialogs;
    std::array<int, 3> thresholds{25, 50, 75};
    std::array<std::string, 4> colors{"#DB4545", "#DB8311", "#2982CE", "#008866"};
    Profile& current() { return profiles.at(active); }
};
std::filesystem::path configPath();
std::filesystem::path logPath();
std::filesystem::path trafficLogDirectory();
Preferences loadSettings(const std::filesystem::path& path);
void saveSettings(const Preferences& prefs, const std::filesystem::path& path);
void appendLog(const std::filesystem::path& path, const std::string& line);
void clearLogs(const std::filesystem::path& path);
struct Adapter;
Profile copyProfile(const Profile& source, std::string name);
int matchNetwork(const Preferences&, const std::vector<Adapter>&, bool activeSignedIn = false);
void settingsTests();
} // namespace quota
