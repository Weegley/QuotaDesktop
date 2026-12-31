#pragma once
#include <cstdint>
#include <functional>
#include <string>
#include <vector>

namespace quota {
using Id = std::int64_t;
struct Response {
    int status = 0;
    std::string body;
    bool timedOut = false; // Transfer timeout with the original network still verified.
};
using Transport = std::function<Response(const std::string&, const std::string&, const std::string&)>;
enum class HireState { Unknown, Form, Pending, Accepted, Rejected, Expired, Login };
std::string normalizeIp(const std::string& ip);
bool validUtc(const std::string& text);
HireState readHire(Response response, bool wasPending = false);
std::string hireRequest(std::string fromUtc, std::string toUtc);

enum class Action {
    Tick,
    Refresh,
    Probe,
    Login,
    Logout,
    Connect,
    Disconnect,
    Renew,
    DisconnectDevice,
    ChangePassword,
    Usage,
    Wallet
};
struct Automation {
    bool autoLogin = true, autoConnect = false, keepAlive = true, autoReconnect = true;
    bool operator==(const Automation&) const = default;
};
struct SessionSettings {
    bool afterServer = false, afterReset = true, protectWallet = true;
    int reserveMB = 0, renewBefore = 300, pollSeconds = 15;
};
struct Options : Automation, SessionSettings {
    bool remember = true;
};
struct Request {
    Action action = Action::Tick;
    std::string username, password, newPassword, localIp, trustedShip, deviceIp;
    Id pausedSession = 0; // A delayed response may still list the session we just disconnected.
    Id deviceId = 0; // Device selection or expected local session for a manual command.
    Options options;
    bool paused = false, loggedOut = false, disconnectOnLogout = true, russian = false;
    bool requirePasswordCheck = false;
    bool connectAfterLogin = false;
    bool disconnectOnSleep = false;
};
struct Device {
    Id id = 0;
    std::string ip, since;
    int remaining = -1;
};
struct Day {
    std::string date;
    double mb = 0;
};
enum class DailyStatus { Available, Empty, Missing, Unavailable, Invalid, Partial };
struct Carrier {
    Id id = 0;
    std::string name, period, resetUtc;
    double limit = -1, used = -1;
    std::vector<Day> days;
    DailyStatus dailyStatus = DailyStatus::Available;
    int dailyHttp = 0;
    std::string dailyAsOf;
    bool dailyStale = false;
};
struct Transaction {
    std::string date, type;
    double amount = 0;
};
struct Snapshot {
    bool signInRequired = false;
    bool wakeLoginAccepted = false;
    Id acceptedStop = 0; // Local session acknowledged by this disconnect request only.
    bool reachable = false, trusted = false, authenticated = false, connected = false;
    bool foreign = false, ownerKnown = false, paused = false, loggedOut = false;
    bool changeRequired = false, loginFailed = false, quotaBlocked = false, passwordChanged = false;
    // Per-result provenance for passive observers. A countdown or cached quota is not a measurement.
    bool devicesRead = false, quotaRead = false, carrierRead = false;
    bool webmail = false, devicesKnown = false, quotaKnown = false, volumeEnabled = false;
    std::string vessel, version, shipKey, email, provider, period, resetUtc, message, lastRenew;
    Id sessionId = 0, carrierId = 0;
    int remaining = -1, nextRenew = -1, maxDevices = -1, resetSeconds = -1, timeLeft = -1;
    double limit = -1, used = -1, balance = -1;
    std::string currency;
    std::vector<Device> devices;
    bool usageLoaded = false;
    std::vector<Carrier> carriers;
    std::vector<Transaction> transactions;
    bool error = false, changed = true, hireRequired = false, termsRequired = false;
    std::string debug; // One poll's decisions. Never include account, device or session identifiers.
};
struct UsageReport {
    std::vector<Carrier> carriers;
    bool loaded = false, failed = false, timedOut = false, invalidAccount = false;
    void merge(UsageReport fresh);
};
// Read-only report, independent of the session state machine.
UsageReport fetchUsage(const Snapshot& verified, const Transport& transport);

class Core {
public:
    explicit Core(std::function<Id()> clock = {}) : clock_(clock) {}
    void networkLost(bool wokeFromSleep = false, Id beforeSleep = 0);
    enum class SleepStop { Skipped, Accepted, Unconfirmed, Rejected };
    SleepStop disconnectForSleep(Id expected, const std::string& ip, const Transport&);
    void refreshSoon() { nextPoll = nextQuota = 0; }
    bool due() const;
    Snapshot countdown() const;
    Snapshot run(const Request&, const Transport&);

private:
    Id timeNow() const;
    Snapshot snapshotAt(Id now) const;
    std::function<Id()> clock_;
    Snapshot state;
    Id walletRetrySession = 0;
    Id seenSession = 0, sessionCarrier = 0, sessionPeriodEnd = -1, sessionExpires = -1;
    bool explicitCarrier = false;
    std::int64_t nextPoll = 0, nextQuota = 0, retryAt = 0, renewAt = 0, measured = 0, quotaMeasured = 0;
    Id loginRetryAt = 0;
    int failureCount = 0, renewAttempts = 0, renewBaseline = -1, duration = 0;
    enum class Reconnect { None, Outage, Server, Sleep };
    Id sleepSession = 0;
    Reconnect reconnect = Reconnect::None;
    bool startup = true, outage = false, resume = false, blockedLogin = false;
    std::string lastIp, lastShip, lastUser;
    Id refusedCarrier = 0, refusedEnd = -1, renewBaselineAt = 0;
    // A session's NoQuota status can contradict fresh counters even without an outage.
    Id unavailableSession = 0, unavailableUntil = 0, walletStopSession = 0, conflictCooldown = 0;
    struct QuotaCheck {
        Id due = 0, finalAt = 0, serverTime = 0, periodStart = 0;
        bool final = false;
    } quotaCheck;
    bool awaitingLogin = false;
    std::string sessionIp;
};
} // namespace quota
