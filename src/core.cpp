#include "core.h"
#include <winsock2.h>
#include <ws2tcpip.h>
#include <nlohmann/json.hpp>
#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <ctime>
#include <limits>
#include <locale>
#include <optional>
#include <set>
#include <sstream>
#include <utility>

namespace quota {
namespace {
using Json = nlohmann::json;
using namespace std::chrono;

const Json& field(const Json& j, const char* key) {
    static const Json nil;
    auto it = j.find(key);
    return it == j.end() ? nil : *it;
}
std::string str(const Json& j, const char* key) {
    const Json& v = field(j, key);
    return v.is_string() ? v.get<std::string>() : std::string{};
}
Id idOf(const Json& j) {
    if (j.is_number_unsigned() && j.get<std::uint64_t>() > std::uint64_t((std::numeric_limits<Id>::max)()))
        return 0;
    return j.is_number_integer() && j.get<Id>() > 0 ? j.get<Id>() : 0;
}
int count(const Json& j, const char* key) {
    const auto& n = field(j, key);
    return n.is_number_integer() && n >= 0 && n <= 2147483647 ? n.get<int>() : -1;
}
double amount(const Json& j, const char* key) {
    const auto& n = field(j, key);
    return n.is_number() && std::isfinite(n.get<double>()) ? n.get<double>() : -1;
}
std::string fold(std::string s) {
    for (auto& c : s)
        if (c >= 'A' && c <= 'Z')
            c += 32;
    return s;
}
bool validIP(const std::string& s) {
    if (s.empty() || s.size() > 15 || s.front() == '.' || s.back() == '.' || s == "0.0.0.0")
        return false;
    int dots = 0, n = 0, len = 0;
    for (char c : s) {
        if (c == '.') {
            if (!len)
                return false;
            ++dots;
            n = len = 0;
        } else if (c >= '0' && c <= '9') {
            if ((len && !n) || ++len > 3 || (n = n * 10 + c - '0') > 255)
                return false;
        } else
            return false;
    }
    return dots == 3;
}
Id utc(const std::string& s) {
    // Dualog returns UTC with optional fractional seconds.
    if (s.size() < 20 || s.back() != 'Z')
        return -1;
    constexpr char pattern[] = "0000-00-00T00:00:00";
    for (size_t i = 0; i < 19; ++i) {
        if (pattern[i] == '0' ? (s[i] < '0' || s[i] > '9') : s[i] != pattern[i])
            return -1;
    }
    if (s.size() > 20 && (s.size() == 21 || s[19] != '.' ||
                          !std::all_of(s.begin() + 20, s.end() - 1, [](char c) { return c >= '0' && c <= '9'; })))
        return -1;
    int y, m, d, h, mi, sec;
    if (sscanf_s(s.c_str(), "%4d-%2d-%2dT%2d:%2d:%2d", &y, &m, &d, &h, &mi, &sec) != 6)
        return -1;
    year_month_day date{year(y), month(unsigned(m)), day(unsigned(d))};
    if (!date.ok() || h < 0 || h > 23 || mi < 0 || mi > 59 || sec < 0 || sec > 59)
        return -1;
    return duration_cast<seconds>(sys_days(date).time_since_epoch()).count() + 3600 * h + 60 * mi + sec;
}
std::string formatNow(const char* format, int daysAgo = 0) {
    std::time_t now = std::time(nullptr) - daysAgo * 86400;
    std::tm parts{};
    if (daysAgo)
        gmtime_s(&parts, &now);
    else
        localtime_s(&parts, &now);
    char out[64]{};
    std::strftime(out, sizeof(out), format, &parts);
    return out;
}
int timeLeft(int value, Id elapsed) {
    return value < 0 ? -1 : int((std::max)(Id(0), value - (std::max)(Id(0), elapsed)));
}
struct Failure {
    int status;
};
bool success(int http) {
    return http >= 200 && http < 300;
}
Json parse(const Response& r) {
    if (!success(r.status))
        throw Failure{r.status};
    if (r.status == 204)
        return nullptr;
    auto j = Json::parse(r.body, nullptr, false);
    if (j.is_discarded())
        throw Failure{-1};
    return j;
}

struct Api {
    const Transport& transport;
    Response send(const std::string& method, const std::string& path, const std::string& body = {}) const {
        try {
            return transport(method, "/api/v1/" + path, body);
        } catch (...) {
            throw Failure{0};
        }
    }
    Json get(const std::string& path) const { return parse(send("GET", path)); }
    Response post(const std::string& path, const Json& body = nullptr) const {
        return send("POST", path, body.is_null() ? std::string{} : body.dump());
    }
};
bool accepted(const Response& r, bool explicitConfirmation = false) {
    if (!success(r.status))
        return false;
    if (r.status == 204)
        return true;
    if (r.body.empty())
        return !explicitConfirmation;
    const auto j = Json::parse(r.body, nullptr, false);
    if (j.is_discarded() || j.is_null())
        return false;
    if (j.is_boolean())
        return j.get<bool>();
    if (!j.is_object())
        return !explicitConfirmation && idOf(j) > 0;
    if (!field(j, "error").is_null() || !field(j, "errors").empty() || count(j, "status") >= 400)
        return false;
    if (j.contains("success"))
        return field(j, "success") == true;
    return !explicitConfirmation && !j.empty() && !j.contains("detail");
}
std::vector<Device> activeDevices(const Api& api) {
    auto rows = api.get("Internet/Login/Active");
    if (!rows.is_array())
        throw Failure{-1};
    std::vector<Device> list;
    for (const auto& row : rows) {
        Device d{idOf(field(row, "id")), str(row, "ipAddress"), str(row, "logonTime"),
                 count(row, "remainingTimeSec")};
        // Remote IPv6 entries can be displayed and monitored. Session ownership
        // and all commands still require the original strict IPv4 validation.
        const bool v6 = d.ip.find(':') != std::string::npos;
        if (v6)
            d.ip = normalizeIp(d.ip);
        if (!d.id || (v6 ? d.ip.empty() || d.ip == "::" || d.ip.starts_with("::ffff:") : !validIP(d.ip)) ||
            field(row, "status") != 0 || !field(row, "logoutTime").is_null())
            throw Failure{-1};
        list.push_back(std::move(d));
    }
    return list;
}
bool hasDevice(const std::vector<Device>& rows, Id id, const std::string& ip) {
    return id > 0 && validIP(ip) &&
           std::count_if(rows.begin(), rows.end(), [&](const Device& d) { return d.ip == ip; }) == 1 &&
           std::any_of(rows.begin(), rows.end(), [&](const Device& d) { return d.id == id && d.ip == ip; });
}

// Do not infer ownership from IsLoggedIn alone. Another account may use the
// same local IP while the profile's own Active list is empty.
Id observe(const Api& api, Snapshot& s, const std::string& ip, auto onSample) {
    s.ownerKnown = s.foreign = s.connected = s.devicesKnown = false;
    s.sessionId = 0;
    s.remaining = s.nextRenew = -1;
    s.devices.clear();
    const auto mine = api.get("Internet/Login/IsLoggedIn");
    const auto local = api.get("Internet/Login/IsSomeoneLoggedIn");
    onSample(); // remainingTimeSec belongs to this response, before the device list.
    s.devices = activeDevices(api);
    s.devicesRead = s.devicesKnown = true;
    if (!validIP(ip))
        return 0;
    const bool listed = std::any_of(s.devices.begin(), s.devices.end(), [&](const auto& x) { return x.ip == ip; });
    const auto& info = field(local, "loginInfo");
    const auto who = fold(str(field(local, "userInfo"), "email"));
    if (!listed && (mine == false || mine == 0) &&
        (local == false || local.is_null() ||
         (local.contains("loginInfo") && info.is_null() && field(local, "userInfo").is_null()))) {
        s.ownerKnown = true;
        return 0;
    }
    if (who.empty() || s.email.empty() || str(info, "ipAddress") != ip)
        return 0;
    if (who != fold(s.email)) {
        s.foreign = s.ownerKnown = true;
        return 0;
    }
    auto id = idOf(field(info, "id"));
    if (!(mine == true || idOf(mine) == id) || field(info, "status") != 0 ||
        !field(info, "logoutTime").is_null() || !hasDevice(s.devices, id, ip))
        return 0;
    s.ownerKnown = s.connected = true;
    s.sessionId = id;
    s.remaining = count(info, "remainingTimeSec");
    return idOf(field(info, "carrierVesselId"));
}

struct Period {
    Id start = -1, now = -1, end = -1;
    bool follows(Id previousEnd) const {
        return previousEnd >= 0 && start >= previousEnd && now >= start && end > now;
    }
};
std::optional<int> readQuota(const Api& api, Snapshot& s, const Json& current, int reserve, int& duration, Period& period,
              std::ostream& debug) {
    auto reject = [&](const char* reason, int interval) {
        debug << "quotaCheck=" << reason << ' ';
        return interval;
    };
    s.limit = s.used = s.balance = -1;
    s.period.clear();
    s.resetUtc.clear();
    s.resetSeconds = s.timeLeft = -1;
    s.quotaKnown = s.quotaBlocked = false;
    auto overview = api.get("Internet/Quota/Overview");
    s.currency = str(overview, "quotaCurrency");
    s.maxDevices = count(overview, "maxNumberOfDevices");
    const auto& max = field(overview, "maxNumberOfDevices");
    if (max.is_number_integer() && max <= 0)
        s.maxDevices = 0;
    const auto& mb = field(overview, "mbQuotaEnabled");
    const auto& time = field(overview, "timeQuotaEnabled");
    if (!mb.is_boolean() || !time.is_boolean() || !s.carrierId)
        return reject("invalid_overview", 15);
    s.volumeEnabled = mb == true;
    int interval = 60;
    if (s.volumeEnabled) {
        auto key = std::to_string(s.carrierId);
        const auto q = api.get("Internet/Quota/Carrier?carrierId=" + key);
        auto response = api.send("GET", "Internet/Traffic/Me/Quota?methodId=" + key);
        if (!response.status && response.timedOut)
            return std::nullopt;
        const auto used = parse(response);
        if (field(q, "carrierId") != s.carrierId || field(used, "carrierId") != s.carrierId) {
            debug << "limitCarrier=" << idOf(field(q, "carrierId"))
                  << " usageCarrier=" << idOf(field(used, "carrierId")) << ' ';
            return reject("carrier_mismatch", 5);
        }
        const auto& dates = field(q, "periodDetails");
        const auto now = utc(str(dates, "currentTime")), end = utc(str(dates, "periodEnd"));
        period = {utc(str(dates, "periodStart")), now, end};
        if (s.connected && s.remaining >= 0 && !duration) {
            for (const auto& d : s.devices)
                if (d.id == s.sessionId) {
                    const Id start = utc(d.since);
                    if (start >= 0 && start <= now && now - start + s.remaining <= 2147483647)
                        duration = int(now - start + s.remaining);
                }
        }
        s.period = str(q, "periodName");
        s.resetUtc = str(dates, "periodEnd");
        if (now >= 0 && end > now && end - now < 2147483647)
            s.resetSeconds = int(end - now);
        if (now >= 0 && end >= 0 && end <= now)
            return reject("period_expired", 5);
        s.limit = amount(q, "freeQuota");
        s.used = amount(used, "freeQuotaUsed");
        s.balance = amount(used, "userBalance");
        if (s.limit < 0 || s.used < 0)
            return reject(s.limit < 0 ? "invalid_limit" : "invalid_usage", 15);
        debug << "limitMB=" << s.limit << " usedMB=" << s.used << " resetInSec=" << s.resetSeconds << ' ';
        const double left = s.limit - s.used;
        interval = left > 200 ? 60 : left > 100 ? 30 : left >= 20 ? 10 : 5;
        s.quotaBlocked = reserve >= 0 ? left <= reserve : (left <= 0 && s.balance <= 0);
        if (s.quotaBlocked)
            debug << (reserve >= 0 ? "volumeStop=reserve " : "volumeStop=exhausted ");
    }
    if (time == true) {
        auto t = api.get("Internet/Traffic/Me/Time");
        int total = count(t, "totalTimeSec"), used = count(t, "spentTimeSec");
        if (total < 0 || used < 0)
            return reject("invalid_time_quota", 15);
        if (total > 0) {
            s.timeLeft = (std::max)(0, total - used);
            debug << "timeLeftSec=" << s.timeLeft << ' ';
            if (!s.timeLeft)
                s.quotaBlocked = true;
            else
                interval = (std::min)(interval, s.timeLeft);
        }
    }
    const auto gateway = api.get("Carrier/CurrentCarrierId");
    if (field(current, "id") != gateway) {
        debug << "gateway=" << idOf(gateway) << ' ';
        return reject("gateway_changed", 5);
    }
    if (s.resetSeconds > 0)
        interval = (std::min)(interval, s.resetSeconds);
    s.quotaKnown = true;
    debug << "quotaCheck=confirmed ";
    return interval;
}

void readUsage(const Api& api, Snapshot& s) {
    s.usageLoaded = false;
    s.carriers.clear();
    auto channels = api.get("Carrier/Available");
    // Each additional provider can trigger two requests. Reject malformed
    // lists before issuing any of those requests or replacing cached rows.
    if (!channels.is_array() || channels.size() > 128)
        throw Failure{-1};
    std::set<Id> ids;
    for (const auto& channel : channels) {
        const auto id = idOf(field(channel, "id"));
        if (!id || !ids.insert(id).second)
            throw Failure{-1};
    }
    Json usage;
    // Daily history is optional. A malformed response must not invalidate session ownership or quota.
    int dailyHttp = 0;
    try {
        const auto r = api.send("GET", "Internet/Traffic/Me/DailyUsage");
        dailyHttp = r.status;
        if (success(dailyHttp))
            usage = Json::parse(r.body, nullptr, false);
    } catch (const Failure& failure) {
        dailyHttp = failure.status;
    }
    const auto& days = field(usage, "carrierUsage");
    for (const auto& channel : channels) {
        Carrier carrier;
        carrier.id = idOf(field(channel, "id"));
        if (!carrier.id)
            continue;
        carrier.name = str(channel, "description");
        const auto key = std::to_string(carrier.id);
        const auto& rows = field(days, key.c_str());
        carrier.dailyHttp = dailyHttp;
        if (!success(dailyHttp))
            carrier.dailyStatus = DailyStatus::Unavailable;
        else if (dailyHttp == 204 || (days.is_object() && !days.contains(key)))
            carrier.dailyStatus = DailyStatus::Missing;
        else if (!days.is_object() || !rows.is_array())
            carrier.dailyStatus = DailyStatus::Invalid;
        else if (rows.empty())
            carrier.dailyStatus = DailyStatus::Empty;
        else {
            for (const auto& row : rows) {
                auto mb = amount(row, "megabyteUsage");
                auto date = str(row, "date");
                if (mb >= 0 && (date.size() == 10 || (date.size() > 10 && date[10] == 'T')) &&
                    utc(date.substr(0, 10) + "T00:00:00Z") >= 0)
                    carrier.days.push_back({date.substr(0, 10), mb});
            }
            if (carrier.days.size() != rows.size())
                carrier.dailyStatus = carrier.days.empty() ? DailyStatus::Invalid : DailyStatus::Partial;
        }
        if (s.quotaKnown && s.carrierId == carrier.id) {
            carrier.limit = s.limit;
            carrier.used = s.used;
            carrier.period = s.period;
            carrier.resetUtc = s.resetUtc;
        } else if (s.volumeEnabled && s.carrierId != carrier.id) {
            auto qr = api.send("GET", "Internet/Quota/Carrier?carrierId=" + key);
            auto tr = api.send("GET", "Internet/Traffic/Me/Quota?methodId=" + key);
            if (success(qr.status) && success(tr.status)) {
                auto q = parse(qr), t = parse(tr);
                if (field(q, "carrierId") == carrier.id && field(t, "carrierId") == carrier.id) {
                    carrier.limit = amount(q, "freeQuota");
                    carrier.used = amount(t, "freeQuotaUsed");
                    carrier.period = str(q, "periodName");
                    carrier.resetUtc = str(field(q, "periodDetails"), "periodEnd");
                }
            }
        }
        s.carriers.push_back(std::move(carrier));
    }
    s.usageLoaded = true;
}
void readWallet(const Api& api, Snapshot& s) {
    s.transactions.clear();
    auto rows =
        api.get("Internet/Quota/Transactions?fromDate=" + formatNow("%Y-%m-%d", 90) + "&offset=0&maxSize=100");
    if (!rows.is_array())
        throw Failure{-1};
    for (const auto& row : rows)
        s.transactions.push_back({str(row, "timestamp"), str(row, "type"), amount(row, "topUpValue")});
}
} // namespace

UsageReport fetchUsage(const Snapshot& verified, const Transport& transport) {
    UsageReport result;
    if (!verified.trusted || !verified.authenticated || verified.email.empty()) {
        result.invalidAccount = true;
        return result;
    }
    bool denied = false;
    const Transport get = [&](const std::string& method, const std::string& path, const std::string& body) {
        if (denied || method != "GET" || !body.empty())
            return Response{};
        auto response = transport(method, path, body);
        denied = response.status == 401;
        if (path == "/api/v1/Internet/Traffic/Me/DailyUsage")
            result.timedOut = response.timedOut;
        return response;
    };
    try {
        Api api{get};
        const auto email = str(api.get("Account/AccountInfo"), "email");
        if (fold(email) != fold(verified.email)) {
            result.invalidAccount = true;
            return result;
        }
        Snapshot report;
        report.volumeEnabled = verified.volumeEnabled;
        report.carrierId = verified.carrierId;
        readUsage(api, report);
        result.carriers = std::move(report.carriers);
        result.loaded = true;
    } catch (const Failure&) {
        result.failed = true;
    }
    result.invalidAccount = denied;
    return result;
}

void UsageReport::merge(UsageReport fresh) {
    if (fresh.invalidAccount) {
        *this = {};
        failed = true;
        return;
    }
    if (!fresh.loaded) {
        failed = true;
        timedOut = fresh.timedOut;
        for (auto& row : carriers) {
            row.dailyStale = !row.dailyAsOf.empty();
            row.used = row.limit = -1;
        }
        return;
    }
    const auto stamp = formatNow("%Y-%m-%d %H:%M:%S");
    for (auto& row : fresh.carriers) {
        if (row.dailyStatus == DailyStatus::Available || row.dailyStatus == DailyStatus::Empty ||
            row.dailyStatus == DailyStatus::Missing) {
            row.dailyAsOf = stamp;
            continue;
        }
        fresh.failed = true;
        auto previous = std::find_if(carriers.begin(), carriers.end(), [&](const Carrier& old) {
            return old.id == row.id && !old.dailyAsOf.empty();
        });
        if (previous != carriers.end()) {
            row.days = std::move(previous->days);
            row.dailyAsOf = std::move(previous->dailyAsOf);
            row.dailyStale = true;
        }
    }
    *this = std::move(fresh);
}

std::string normalizeIp(const std::string& ip) {
    if (ip.empty() || ip.size() >= INET6_ADDRSTRLEN ||
        ip.find_first_not_of("0123456789abcdefABCDEF.:") != std::string::npos)
        return {};
    const int family = ip.find(':') == std::string::npos ? AF_INET : AF_INET6;
    IN6_ADDR address{};
    char text[INET6_ADDRSTRLEN]{};
    if (InetPtonA(family, ip.c_str(), &address) != 1 || !InetNtopA(family, &address, text, sizeof(text)))
        return {};
    return text;
}

bool validUtc(const std::string& text) {
    return utc(text) >= 0;
}

HireState readHire(Response response, bool wasPending) {
    if (response.status == 401)
        return HireState::Login;
    if (response.status == 204)
        return wasPending ? HireState::Rejected : HireState::Form;
    const auto j = Json::parse(response.body, nullptr, false);
    if (str(j, "detail") == "User must have a hire")
        return HireState::Expired;
    const auto& status = field(j, "status");
    if (!success(response.status) || !status.is_number_integer())
        return HireState::Unknown;
    if (status == 1)
        return HireState::Accepted;
    if (status == 0)
        return HireState::Pending;
    if (status == -1)
        return wasPending ? HireState::Rejected : HireState::Form;
    return HireState::Unknown;
}
std::string hireRequest(std::string fromUtc, std::string toUtc) {
    const auto a = utc(fromUtc), b = utc(toUtc);
    if (fromUtc.size() != 20 || toUtc.size() != 20 || a < 0 || b < a)
        return {};
    return Json{{"fromDate", fromUtc}, {"toDate", toUtc}}.dump();
}

Core::SleepStop Core::disconnectForSleep(Id expected, const std::string& ip, const Transport& transport) {
    if (!expected || expected != seenSession || sessionIp != ip || !state.connected || !state.ownerKnown ||
        !state.trusted || !state.authenticated || state.foreign || state.loggedOut || state.paused ||
        state.quotaBlocked || walletRetrySession || state.email.empty())
        return SleepStop::Skipped;
    try {
        const Api api{transport};
        const auto ship = api.get("Ship");
        if (Json::array({field(ship, "id"), field(ship, "serial"), field(ship, "name")}).dump() != lastShip)
            return SleepStop::Skipped;
        Snapshot verified;
        verified.email = state.email;
        if (fold(str(api.get("Account/AccountInfo"), "email")) != fold(verified.email))
            return SleepStop::Skipped;
        observe(api, verified, ip, [] {});
        if (!verified.connected || !verified.ownerKnown || verified.sessionId != expected)
            return SleepStop::Skipped;
        // A lost response can mean that the server already closed the session.
        // Reconcile on wake, never repeat the logout or sign out of the portal.
        auto reply = api.post("Internet/Login/Logout?ipAddress=" + ip);
        if (reply.status && !accepted(reply))
            return SleepStop::Rejected;
        sleepSession = expected;
        reconnect = Reconnect::Sleep;
        // If the response was lost, the old status is needed to distinguish
        // our logout from a server quota refusal during sleep.
        if (reply.status)
            seenSession = 0;
        refreshSoon();
        return reply.status ? SleepStop::Accepted : SleepStop::Unconfirmed;
    } catch (const Failure&) {
        return SleepStop::Skipped;
    }
}

void Core::networkLost(bool wokeFromSleep, Id beforeSleep) {
    // Windows may turn off the adapter before the suspend broadcast. Remember
    // only a verified live session, and only allow expiry recovery in this case.
    // An interrupted poll can clear ownerKnown before we consume the wake.
    // The GUI's last confirmed ID must still match the worker's session.
    if (wokeFromSleep && reconnect != Reconnect::Sleep && !state.foreign && !state.paused &&
        !state.loggedOut && !state.quotaBlocked && !walletRetrySession &&
        (beforeSleep ? beforeSleep == seenSession
                     : state.connected && state.ownerKnown && state.authenticated && state.trusted))
        sleepSession = seenSession;
    unavailableSession = 0;
    quotaCheck = {};
    outage = seenSession != 0;
    nextPoll = nextQuota = retryAt = 0;
    state.ownerKnown = state.quotaKnown = state.devicesKnown = state.reachable = false;
    state.remaining = state.nextRenew = -1;
}

Id Core::timeNow() const {
    return clock_ ? clock_() : duration_cast<seconds>(steady_clock::now().time_since_epoch()).count();
}
bool Core::due() const {
    return timeNow() >= nextPoll;
}
Snapshot Core::snapshotAt(Id now) const {
    Snapshot out = state;
    out.remaining = timeLeft(state.remaining, now - measured);
    out.nextRenew = timeLeft(state.nextRenew, now - measured);
    out.resetSeconds = timeLeft(state.resetSeconds, now - quotaMeasured);
    out.timeLeft = timeLeft(state.timeLeft, now - quotaMeasured);
    return out;
}
Snapshot Core::countdown() const {
    auto result = snapshotAt(timeNow());
    result.devicesRead = result.quotaRead = result.carrierRead = false;
    result.changed = false;
    result.passwordChanged = false;
    return result;
}

Snapshot Core::run(const Request& r, const Transport& transport) {
    const auto action = r.action;
    const bool manualConnect = action == Action::Connect || (action == Action::Login && r.connectAfterLogin);
    const auto& o = r.options;
    const bool tick = action == Action::Tick;
    Id now = timeNow();
    if (lastUser != r.username || lastShip != r.trustedShip) {
        *this = Core(clock_);
        lastUser = r.username;
        lastShip = r.trustedShip;
    }
    if (lastIp != r.localIp) {
        if (!lastIp.empty())
            networkLost();
        lastIp = r.localIp;
    }
    if (!r.disconnectOnSleep || r.paused || r.loggedOut || action == Action::Login || action == Action::Logout ||
        manualConnect || action == Action::ChangePassword || action == Action::Probe ||
        action == Action::Disconnect || (action == Action::DisconnectDevice && r.deviceIp == r.localIp)) {
        sleepSession = 0;
        if (reconnect == Reconnect::Sleep)
            reconnect = Reconnect::None;
    }
    // A pending retry may outlive a profile or tray setting change.
    if ((reconnect == Reconnect::Outage && !o.autoReconnect) || (reconnect == Reconnect::Server && !o.afterServer))
        reconnect = Reconnect::None;
    auto& s = state;
    s.devicesRead = s.quotaRead = s.carrierRead = false;
    s.changed = true;
    s.passwordChanged = false;
    s.paused = r.paused;
    s.loggedOut = r.loggedOut || blockedLogin;
    // Keep traces local to this request. Only fixed labels and selected numeric
    // measurements may reach the log, never server text or personal identifiers.
    std::ostringstream debug;
    debug.imbue(std::locale::classic());
    debug.precision(12);
    const char* renewal = nullptr;
    bool retryScheduled = false;
    auto text = [&](const char* en, const char* ru) { return std::string(r.russian ? ru : en); };
    bool wakeLoginAccepted = false;
    Id acceptedStop = 0;
    auto finish = [&](std::string message = {}, bool error = false) {
        s.message = std::move(message);
        s.error = error;
        if (blockedLogin)
            s.loggedOut = true;
        // A slow quota read can consume several seconds of the observed session.
        auto result = snapshotAt(timeNow());
        result.wakeLoginAccepted = wakeLoginAccepted;
        result.acceptedStop = acceptedStop;
        if (s.changed) {
            // Manual requests may return before the quota branch (e.g. denied
            // wallet history). Keep the pending logout for this session only.
            if (walletRetrySession && walletRetrySession == s.sessionId && s.connected &&
                s.quotaBlocked && o.protectWallet && now < retryAt) {
                retryScheduled = true;
                nextPoll = (std::min)(nextPoll, retryAt);
            }
            // Only consecutive failed attempts climb the retry ladder. A
            // confirmed quota stop also completes a successful server check.
            if (!retryScheduled) {
                failureCount = 0;
                retryAt = walletRetrySession = 0;
            }
            if (renewal)
                debug << "renew=" << renewal << " nextRenewSec=" << result.nextRenew << ' ';
            if (s.quotaKnown && nextQuota > now)
                debug << "quotaInSec=" << nextQuota - now << ' ';
            if (retryAt > now)
                debug << "retryInSec=" << retryAt - now << ' ';
            if (loginRetryAt > now)
                debug << "loginRetryInSec=" << loginRetryAt - now << ' ';
            debug << "pollInSec=" << (std::max)(Id(0), nextPoll - now);
            result.debug = std::move(debug).str();
        }
        return result;
    };
    auto fail = [&](const char* en, const char* ru) { return finish(text(en, ru), true); };
    auto stopLogin = [&] {
        s.loggedOut = blockedLogin = true;
        reconnect = Reconnect::None;
        startup = resume = outage = false;
    };
    auto cleared = [&] {
        Snapshot clean;
        clean.version = s.version;
        clean.vessel = s.vessel;
        clean.shipKey = s.shipKey;
        clean.reachable = s.reachable;
        clean.trusted = s.trusted;
        clean.loggedOut = s.loggedOut;
        clean.paused = s.paused;
        s = std::move(clean);
    };
    if (action == Action::Disconnect || action == Action::Logout ||
        (action == Action::DisconnectDevice && r.deviceIp == r.localIp))
        s.paused = true;
    if (action == Action::Logout)
        s.loggedOut = true;
    if (action == Action::Login) {
        s.loggedOut = false;
        s.loginFailed = s.changeRequired = false;
    }
    if (manualConnect) {
        reconnect = Reconnect::None;
        startup = resume = false;
        s.hireRequired = s.termsRequired = false;
    }
    if (s.paused || s.loggedOut || !o.autoReconnect || action == Action::ChangePassword) {
        unavailableSession = 0;
        quotaCheck = {};
    }
    if (s.paused || s.loggedOut) {
        reconnect = Reconnect::None;
        resume = outage = false;
        startup = false;
    }
    if (tick && (now < nextPoll || s.loggedOut || blockedLogin)) {
        s.changed = false;
        return finish(s.message, s.error);
    }
    // Consume before any I/O so a failed check cannot authorize a later POST.
    const auto pending = std::exchange(quotaCheck, QuotaCheck{});
    const bool previouslyOnline = s.connected && s.ownerKnown && !s.foreign && s.sessionId == seenSession &&
                                  s.trusted && s.authenticated && s.quotaKnown && !s.quotaBlocked;
    // A later transport failure must not revive an expired wallet retry.
    if (now >= retryAt)
        walletRetrySession = 0;
    nextPoll = now + std::clamp(o.pollSeconds, 1, 300);
    const Api api{transport};
    bool signedInNow = false;
    auto backoff = [&]() {
        constexpr int delays[] = {5, 15, 30, 60, 120, 300};
        retryScheduled = true;
        // An early manual request can fail while a protective logout is pending.
        // Keep its original deadline even if the network retry would be later.
        const auto deadline = now + delays[failureCount];
        retryAt = walletRetrySession && now < retryAt ? (std::min)(retryAt, deadline) : deadline;
        nextPoll = retryAt;
        failureCount = (std::min)(5, failureCount + 1);
    };
    try {
        const auto shipResponse = api.send("GET", "Ship");
        if (shipResponse.status == 503 && seenSession && sessionPeriodEnd > 0 && !s.quotaBlocked &&
            !walletRetrySession && !s.paused && o.autoReconnect && sessionIp == r.localIp) {
            unavailableSession = seenSession;
            unavailableUntil = timeNow() + 360; // One maximum backoff interval plus time to verify.
        }
        auto ship = parse(shipResponse);
        if (str(ship, "name").empty() || !idOf(field(ship, "id")) || str(ship, "serial").empty())
            throw Failure{-1};
        s.vessel = str(ship, "name");
        s.version = str(ship, "version");
        s.shipKey = Json::array({ship["id"], ship["serial"], s.vessel}).dump();
        s.reachable = true;
        s.trusted = !r.trustedShip.empty() && r.trustedShip == s.shipKey;
        if (!s.trusted || action == Action::Probe) {
            cleared();
            if (action == Action::Probe)
                return finish(text("Server found", "Сервер найден"));
            stopLogin();
            return fail("Confirm this server before signing in", "Подтвердите сервер перед входом");
        }
        if (!validIP(r.localIp)) {
            cleared();
            return fail("Local IPv4 unavailable", "Локальный IPv4 недоступен");
        }
        if (action == Action::ChangePassword) {
            if (r.username.empty() || r.password.empty() || r.newPassword.empty())
                return fail("Enter email and both passwords", "Укажите почту и оба пароля");
            const auto email = s.authenticated && !s.email.empty() ? s.email : r.username;
            auto reply = api.post("Password/Change",
                                  {{"email", email}, {"oldPassword", r.password}, {"newPassword", r.newPassword}});
            if (!accepted(reply, true))
                return fail("Password change was not confirmed", "Смена пароля не подтверждена");
            cleared();
            s.passwordChanged = true;
            s.loggedOut = blockedLogin = false;
            return finish(text("Password changed", "Пароль изменён"));
        }
        if (s.loggedOut && action != Action::Logout) {
            cleared();
            return fail("Sign in manually", "Войдите вручную");
        }
        auto auth = api.get("Authentication/IsLoggedIn");
        if (!auth.is_boolean())
            throw Failure{-1};
        if (auth == true && action == Action::Login && r.requirePasswordCheck) {
            cleared();
            stopLogin();
            return fail("An existing session prevented password verification",
                        "Сервер уже авторизовал сессию. Проверить новый пароль не удалось");
        }
        if (auth == false) {
            cleared();
            if (action == Action::Logout)
                return finish(text("Signed out", "Вы вышли из аккаунта"));
            if ((action != Action::Login && (!o.autoLogin || blockedLogin || !o.remember)) || r.username.empty() ||
                r.password.empty()) {
                auto result = finish(text("Sign in required", "Требуется вход"));
                result.signInRequired = action == Action::Connect;
                return result;
            }
            if (now < loginRetryAt) {
                nextPoll = loginRetryAt;
                return fail("Too many sign-in requests. Try again later", "Слишком много попыток входа. Повторите позже");
            }
            auto reply = api.post("Authentication/Login", {{"username", r.username},
                                                           {"password", r.password},
                                                           {"rememberMe", o.remember},
                                                           {"checkChangePassword", true}});
            if (!accepted(reply)) {
                if (reply.status == 429) {
                    nextPoll = loginRetryAt = now + 300;
                    return fail("Too many sign-in requests. Try again later", "Слишком много попыток входа. Повторите позже");
                }
                if (reply.status <= 0 || reply.status == 408 || reply.status >= 500)
                    throw Failure{reply.status};
                auto err = Json::parse(reply.body, nullptr, false);
                stopLogin();
                s.loginFailed = true;
                s.changeRequired = reply.status == 401 || str(err, "detail") == "UserMustChangePassword" ||
                                   reply.body == "UserMustChangePassword" || err == "UserMustChangePassword";
                if (s.changeRequired)
                    return fail("Password change may be required", "Возможно, требуется смена пароля");
                return fail("Sign-in rejected. Check your credentials", "Вход отклонён. Проверьте логин и пароль");
            }
            signedInNow = true;
        }
        auto me = api.get("Account/AccountInfo");
        s.email = str(me, "email");
        if (s.email.empty() || r.username.empty() ||
            (fold(s.email) != fold(r.username) && fold(str(me, "username")) != fold(r.username))) {
            cleared();
            stopLogin();
            return fail("Portal account mismatch", "Учётная запись портала не совпадает с профилем");
        }
        if (action == Action::Login)
            blockedLogin = false;
        s.authenticated = true;
        s.webmail = field(field(me, "webmailAccess"), "access") == true;
        s.loginFailed = s.changeRequired = false;
        auto observeSession = [&] {
            return observe(api, s, r.localIp, [&] { measured = timeNow(); });
        };
        auto binding = observeSession();
        debug << "session="
              << (s.foreign       ? "foreign"
                  : !s.ownerKnown ? "unknown"
                  : s.connected   ? "own"
                                  : "none")
              << ' ';
        if (s.connected)
            debug << "remainingSec=" << s.remaining << " binding=" << binding << ' ';
        const bool localCommand = action == Action::Disconnect || action == Action::Renew ||
                                  (action == Action::Logout && r.disconnectOnLogout);
        if (localCommand && r.deviceId != 0 && (!s.connected || s.sessionId != r.deviceId))
            return fail("Device or session changed", "Устройство или сессия изменились");
        if (s.connected)
            sessionExpires = s.remaining >= 0 ? measured + s.remaining : -1;
        if (action == Action::Logout || action == Action::Disconnect || action == Action::DisconnectDevice) {
            bool device = action == Action::DisconnectDevice && r.deviceIp != r.localIp;
            if (!device)
                awaitingLogin = false;
            bool stop = action != Action::Logout || (r.disconnectOnLogout && s.connected);
            if (stop) {
                const auto& ip = device ? r.deviceIp : r.localIp;
                const Id expected = action == Action::DisconnectDevice ? r.deviceId : s.sessionId;
                if ((!device && (!s.connected || s.sessionId != expected)) || !hasDevice(s.devices, expected, ip))
                    return fail("Device or session changed", "Устройство или сессия изменились");
                auto reply = api.post("Internet/Login/Logout?ipAddress=" + ip);
                if (!accepted(reply))
                    return fail("Disconnect not confirmed", "Отключение не подтверждено");
                if (!device) {
                    acceptedStop = expected;
                    seenSession = 0;
                }
                observeSession();
                if (hasDevice(s.devices, expected, ip))
                    return fail("Waiting for disconnect", "Ожидание отключения");
            }
            if (action == Action::Logout) {
                auto reply = api.post("Authentication/Logout");
                cleared();
                if (!accepted(reply))
                    return fail("Portal logout not confirmed", "Выход с портала не подтверждён");
                return finish(text("Signed out", "Вы вышли из аккаунта"));
            }
            return finish(text("Disconnected", "Отключено"));
        }
        // Only a freshly verified local session can resume automatic connections.
        if (s.connected && s.ownerKnown && s.sessionId != r.pausedSession)
            s.paused = false;
        if (s.foreign || s.connected)
            sleepSession = 0;
        if (s.foreign) {
            reconnect = Reconnect::None;
            startup = resume = outage = awaitingLogin = false;
            seenSession = 0;
        }
        auto current = api.get("Carrier/CurrentCarrier");
        auto previous = s.carrierId;
        s.carrierId = idOf(field(current, "id"));
        s.carrierRead = s.carrierId != 0;
        debug << "carrier=" << s.carrierId << ' ';
        s.provider = str(current, "description");
        if (s.provider.empty())
            s.provider = str(current, "carrier");
        if (!s.carrierId)
            throw Failure{-1};

        // Record the first observed channel for this session. Changing the
        // system gateway alone cannot justify disconnecting a live device.
        bool sessionEnded = false;
        std::optional<Id> noQuotaStop;
        const auto interrupted = std::exchange(unavailableSession, Id{0});
        const bool newSession = s.connected && seenSession != s.sessionId;
        if (s.connected) {
            if (seenSession != s.sessionId) {
                sessionCarrier = 0;
                explicitCarrier = false;
                sessionPeriodEnd = -1;
                renewBaseline = -1;
                duration = renewAttempts = 0;
                s.lastRenew.clear();
            }
            if (binding)
                explicitCarrier = true;
            if (binding && binding != sessionCarrier) {
                sessionCarrier = binding;
                sessionPeriodEnd = -1;
            }
            seenSession = s.sessionId;
            sessionIp = r.localIp;
            reconnect = Reconnect::None;
            startup = resume = outage = awaitingLogin = false;
            s.hireRequired = s.termsRequired = false;
            refusedCarrier = 0;
        } else if (s.ownerKnown && seenSession && !s.foreign) {
            const auto old = api.get("Internet/Login/" + std::to_string(seenSession));
            if (field(old, "id") != seenSession || str(old, "ipAddress") != sessionIp)
                throw Failure{-1};
            const auto reason = count(old, "status");
            debug << "stopReason=" << reason << " outage=" << outage << ' ';
            // DHCP may change our address before Dualog closes the pre-sleep session.
            if (reason == 0 && sleepSession == seenSession && sessionIp != r.localIp)
                return fail("Previous session still active", "Предыдущая сессия ещё активна");
            if (reason == 0 && sessionIp != r.localIp) {
                seenSession = 0;
                reconnect = outage && o.autoReconnect && !s.paused ? Reconnect::Outage : Reconnect::None;
            } else if (reason <= 0)
                return fail("Rechecking session", "Повторная проверка сессии");
            const bool expiredDuringSleep = reason == 5 && sleepSession && sleepSession == seenSession;
            const auto lost = outage;
            outage = false;
            seenSession = 0;
            sessionEnded = true;
            if (reason == 2 || reason == 3) {
                reconnect = Reconnect::None;
                const auto endedId = idOf(field(old, "id"));
                const bool after503 = interrupted == endedId && timeNow() <= unavailableUntil;
                const bool liveStop = !lost && !interrupted && previouslyOnline;
                if (reason == 2 && (liveStop || after503) && endedId != walletStopSession &&
                    sessionCarrier == s.carrierId && sessionIp == r.localIp &&
                    sessionPeriodEnd > 0 && !walletRetrySession)
                    noQuotaStop = timeNow();
                // Even an unbound stop must block a same-period manual retry.
                refusedCarrier = explicitCarrier ? sessionCarrier : s.carrierId;
                refusedEnd = refusedCarrier == sessionCarrier ? sessionPeriodEnd : -1;
                resume = !s.paused && !manualConnect && o.afterReset && refusedEnd >= 0;
            } else if (!s.paused && !manualConnect && reason > 0) {
                if (expiredDuringSleep || (reconnect == Reconnect::Sleep && reason == 4)) {
                    reconnect = Reconnect::Sleep;
                    debug << (expiredDuringSleep ? "sleepStop=expired " : "sleepStop=confirmed ");
                } else if (reason == 4)
                    reconnect = o.afterServer ? Reconnect::Server : Reconnect::None;
                else if (reason == 5 && lost && o.autoReconnect)
                    reconnect = o.keepAlive || sessionExpires > now ? Reconnect::Outage : Reconnect::None;
                else
                    reconnect = Reconnect::None;
            }
        }

        const bool pendingDisconnect = walletRetrySession && walletRetrySession == s.sessionId && now < retryAt;
        const bool checkLiveQuota =
            s.connected && (s.quotaBlocked ? o.protectWallet && sessionCarrier == s.carrierId && !pendingDisconnect
                                           : s.remaining >= 0 && s.remaining <= o.renewBefore);
        const bool refreshQuota = !tick || pending.due || previous != s.carrierId || !s.quotaKnown || now >= nextQuota ||
                                  checkLiveQuota || startup || reconnect != Reconnect::None || sessionEnded ||
                                  newSession;
        Period period;
        if (refreshQuota) {
            const auto interval = readQuota(api, s, current, o.protectWallet ? (std::max)(0, o.reserveMB) : -1,
                                            duration, period, debug);
            if (!interval) {
                // This poll verified the session. Only usage is missing. Do not
                // reconnect, renew or act on a previous balance while waiting.
                now = timeNow();
                debug << "quotaCheck=usage_timeout ";
                s.usageLoaded = false;
                s.carriers.clear();
                s.transactions.clear();
                if (s.connected)
                    renewal = "quota_unknown";
                backoff();
                nextQuota = nextPoll;
                return fail("Quota request timed out. Usage is temporarily unknown",
                            "Истекло время ожидания квоты. Расход временно неизвестен");
            }
            s.quotaRead = s.quotaKnown;
            nextQuota = now + *interval;
            quotaMeasured = now;
        } else
            debug << "quotaCheck=cached ";
        // Infer a channel only after a consistent quota read. A temporary
        // gateway change must not permanently invalidate the original channel.
        const bool inferred = s.connected && s.quotaKnown && !sessionCarrier;
        if (inferred)
            sessionCarrier = s.carrierId;
        // Without a server binding, the portal follows the current gateway.
        // The initial channel remains a guard for automatic wallet disconnects only.
        const bool changedGateway = s.connected && sessionCarrier && sessionCarrier != s.carrierId;
        const bool mismatch = changedGateway && explicitCarrier;
        const bool roaming = changedGateway && !explicitCarrier;
        if (s.connected) {
            const auto channel = mismatch          ? "mismatch"
                                 : !sessionCarrier ? "unknown"
                                 : roaming         ? "gateway"
                                 : explicitCarrier ? "explicit"
                                 : inferred        ? "inferred"
                                                   : "retained";
            debug << "sessionCarrier=" << sessionCarrier << " channel=" << channel << ' ';
            if (mismatch || !s.quotaKnown)
                renewal = mismatch ? "channel_mismatch" : "quota_unknown";
        }
        if (s.connected && !changedGateway && s.quotaKnown && refreshQuota)
            sessionPeriodEnd = period.end;
        if (!s.quotaKnown || mismatch) {
            s.quotaKnown = s.quotaBlocked = false;
            nextPoll = now + 5;
        } else {
            nextPoll = (std::min)(nextPoll, nextQuota);
        }
        if (action == Action::Usage)
            readUsage(api, s);
        if (action == Action::Wallet) {
            try {
                readWallet(api, s);
            } catch (const Failure& e) {
                if (e.status != 403 && e.status != 404)
                    throw;
                return fail("Wallet history unavailable", "История кошелька недоступна");
            }
        }

        if (s.foreign)
            return fail("Another account is online on this device",
                        "На устройстве активно подключение другого аккаунта");
        if (!s.ownerKnown)
            return fail("Cannot verify session owner", "Не удалось определить владельца подключения");
        if (mismatch)
            return fail("Session and server channels differ", "Канал сессии отличается от канала сервера");
        if (!s.quotaKnown)
            return fail("Quota or gateway not confirmed", "Квота или канал не подтверждены");
        // Only a contradictory stop of a verified session can start recovery.
        // Unrelated refusals remain binding until the next billing period.
        bool recoverNoQuota = false;
        if (refusedCarrier && !s.connected) {
            if (s.carrierId == refusedCarrier && refusedEnd < 0)
                refusedEnd = period.end;
            if (s.carrierId == refusedCarrier && period.follows(refusedEnd) && !s.quotaBlocked &&
                s.volumeEnabled && s.limit > s.used) {
                refusedCarrier = 0;
                debug << "quotaReset=confirmed ";
            } else if ((noQuotaStop || pending.due) && s.quotaRead && s.carrierId == refusedCarrier &&
                       sessionIp == r.localIp && o.autoReconnect && !s.paused && !awaitingLogin &&
                       (o.keepAlive || timeNow() < sessionExpires) && s.volumeEnabled && !s.quotaBlocked &&
                       s.limit - s.used > (std::max)(0, o.reserveMB) && period.end == refusedEnd &&
                       period.start >= 0 && period.start <= period.now && period.now < period.end &&
                       (!pending.due || (period.start == pending.periodStart && timeNow() <= pending.due + 60))) {
                const auto at = timeNow();
                // A refresh or a manual click can invalidate a check but cannot advance it.
                const bool scheduledCheck = pending.due && tick && now >= pending.due;
                if (pending.finalAt && (period.now < pending.serverTime ||
                                        (scheduledCheck && period.now == pending.serverTime))) {
                    s.quotaBlocked = true;
                    debug << "quotaConflict=stale ";
                } else if (pending.due && !scheduledCheck) {
                    quotaCheck = pending;
                    quotaCheck.serverTime = period.now;
                } else if (!pending.due || !pending.finalAt) {
                    if (noQuotaStop && *noQuotaStop < conflictCooldown) {
                        // A newly restored session was refused again. Count from the stop,
                        // not the earlier login. Manual refreshes never extend this wait.
                        conflictCooldown = *noQuotaStop + 300;
                        quotaCheck = {conflictCooldown, 0, 0, period.start};
                    } else
                        quotaCheck = {at + 5, at + 15, period.now, period.start};
                } else if (!pending.final) {
                    quotaCheck = {(std::max)(pending.finalAt, at + 1), pending.finalAt, period.now, period.start, true};
                } else {
                    recoverNoQuota = true;
                    debug << "quotaConflict=verified ";
                }
                if (quotaCheck.due) {
                    nextQuota = nextPoll = quotaCheck.due;
                    s.quotaKnown = s.quotaRead = false;
                    debug << "quotaConflict=" << (quotaCheck.finalAt ? "recheck" : "cooldown")
                          << " checkInSec=" << (std::max)(Id{0}, quotaCheck.due - at) << ' ';
                    return finish(text("Rechecking quota after server refusal",
                                       "Перепроверка квоты после отказа сервера"));
                }
            } else if (!manualConnect || s.carrierId == refusedCarrier) {
                s.quotaBlocked = true;
                debug << "quotaReset=pending refusedCarrier=" << refusedCarrier << ' ';
            }
        }
        auto waitForQuota = [&] {
            // Anchor to the quota read, not the latest session poll. An earlier
            // server reset is a reason to recheck, never proof of a new period.
            nextQuota = quotaMeasured + (s.resetSeconds > 0 ? (std::min)(300, s.resetSeconds) : 300);
            if (!s.connected)
                nextPoll = nextQuota;
            else
                nextPoll = (std::min)(nextPoll, now + 5);
        };
        if (s.quotaBlocked) {
            if (reconnect == Reconnect::Sleep)
                reconnect = Reconnect::None;
            debug << "quota=blocked ";
            if (s.connected)
                renewal = "quota_blocked";
            if (roaming && o.protectWallet) {
                waitForQuota();
                debug << "walletProtection=unbound_gateway ";
                return fail("Quota limit reached. Check connection manually",
                            "Лимит квоты. Проверьте подключение вручную");
            }
            if (s.connected && tick && o.protectWallet && !pendingDisconnect) {
                const auto id = s.sessionId;
                const Id verified = observeSession();
                if (!s.connected || s.sessionId != id || (verified && verified != s.carrierId) ||
                    idOf(api.get("Carrier/CurrentCarrierId")) != s.carrierId)
                    return fail("Session changed", "Сессия изменилась");
                debug << "walletProtection=disconnect ";
                walletStopSession = walletRetrySession = id;
                auto reply = api.post("Internet/Login/Logout?ipAddress=" + r.localIp);
                if (!accepted(reply)) {
                    backoff();
                    return fail("Quota disconnect failed", "Не удалось отключиться по лимиту");
                }
                refusedCarrier = s.carrierId;
                refusedEnd = utc(s.resetUtc);
                resume = o.afterReset;
                seenSession = 0;
                observeSession();
                if (s.connected) {
                    backoff();
                    return fail("Waiting for disconnect", "Ожидание отключения");
                }
            }
            if (s.connected && o.protectWallet) {
                if (!pendingDisconnect)
                    nextPoll = (std::min)(nextPoll, now + 5);
            } else if (s.ownerKnown && !s.foreign && (!refusedCarrier || refusedCarrier == s.carrierId))
                waitForQuota();
            return finish(text("Quota limit reached", "Достигнут лимит квоты"));
        }
        // Only the profile's Keep session alive option controls the renewal timer.
        auto scheduleRenewal = [&] {
            duration = (std::max)(duration, s.remaining);
            const int threshold = (std::min)(std::clamp(o.renewBefore, 1, 86400), (std::max)(1, duration / 5));
            s.nextRenew = o.keepAlive ? (std::max)(0, s.remaining - threshold) : -1;
            renewal = !o.keepAlive ? "disabled" : s.nextRenew > 0 ? "scheduled" : "due";
            if (s.nextRenew > 0)
                nextPoll = (std::min)(nextPoll, measured + s.nextRenew);
            return threshold;
        };
        if (!s.connected) {
            const bool connect =
                manualConnect ||
                (tick && !s.paused && now >= retryAt &&
                 (recoverNoQuota || (startup && o.autoConnect) || reconnect != Reconnect::None ||
                  (resume && o.afterReset)));
            if (connect) {
                debug << "connect="
                      << (manualConnect                    ? "manual"
                          : recoverNoQuota                ? "verified_quota"
                          : startup && o.autoConnect       ? "startup"
                          : reconnect == Reconnect::Outage ? "outage"
                          : reconnect == Reconnect::Sleep  ? "wake"
                          : reconnect == Reconnect::Server ? "server"
                                                           : "quota_reset")
                      << ' ';
                if (s.maxDevices < 0)
                    return fail("Device limit unknown", "Не удалось проверить лимит устройств");
                if (awaitingLogin && !manualConnect)
                    return fail("Previous connection unconfirmed", "Предыдущее подключение не подтверждено");
                // Revalidate ownership after the quota requests. A different
                // account could have connected while the display was stale.
                observeSession();
                if (!s.ownerKnown || s.foreign || s.connected ||
                    idOf(api.get("Carrier/CurrentCarrierId")) != s.carrierId)
                    return fail("Session changed", "Сессия изменилась");
                if (reconnect == Reconnect::Sleep &&
                    std::any_of(s.devices.begin(), s.devices.end(), [&](const Device& d) { return d.id == sleepSession; })) {
                    reconnect = Reconnect::None;
                    return fail("Previous session still active", "Предыдущая сессия ещё активна");
                }
                if (s.maxDevices > 0 && s.devices.size() >= static_cast<size_t>(s.maxDevices))
                    return fail("Device limit reached. Open My Devices",
                                "Достигнут лимит устройств. Откройте My Devices");
                const bool waking = reconnect == Reconnect::Sleep && tick;
                reconnect = Reconnect::None;
                startup = resume = false;
                awaitingLogin = true;
                if (recoverNoQuota)
                    conflictCooldown = timeNow() + 300;
                const auto reply = api.post("Internet/Login", {{"ipAddress", ""}});
                if (!accepted(reply)) {
                    if (reply.status <= 0)
                        throw Failure{0};
                    awaitingLogin = false;
                    auto err = Json::parse(reply.body, nullptr, false);
                    auto detail = str(err, "detail");
                    if (detail == "MB quota exceeded") {
                        refusedCarrier = s.carrierId;
                        refusedEnd = utc(s.resetUtc);
                        resume = o.afterReset;
                        s.quotaBlocked = true;
                        waitForQuota();
                        if (recoverNoQuota) {
                            conflictCooldown = timeNow() + 300;
                            quotaCheck = {conflictCooldown, 0, 0, period.start};
                            nextPoll = nextQuota = (std::min)(nextPoll, conflictCooldown);
                            debug << "quotaConflict=cooldown ";
                        }
                        return fail("Quota exceeded", "Квота исчерпана");
                    }
                    if (detail == "User must have a hire") {
                        s.hireRequired = true;
                        return fail("Sign-On required", "Требуется регистрация на судне");
                    }
                    if (detail == "Terms and conditions must be approved") {
                        s.termsRequired = true;
                        return fail("Review terms in the portal", "Ознакомьтесь с условиями на портале");
                    }
                    return fail("Connection rejected", "Подключение отклонено");
                }
                wakeLoginAccepted = waking;
                auto onlineCarrier = observeSession();
                if (!s.connected) {
                    nextPoll = now + 5;
                    return finish(text("Waiting for connection", "Ожидание подключения"));
                }
                awaitingLogin = false;
                s.paused = false;
                seenSession = s.sessionId;
                refusedCarrier = 0;
                sessionExpires = s.remaining >= 0 ? measured + s.remaining : -1;
                sessionIp = r.localIp;
                explicitCarrier = onlineCarrier != 0;
                sessionCarrier = onlineCarrier ? onlineCarrier : s.carrierId;
                debug << "connectedCarrier=" << sessionCarrier << " binding=" << onlineCarrier << ' ';
                if (sessionCarrier != s.carrierId)
                    s.quotaKnown = false;
                sessionPeriodEnd = s.quotaKnown ? utc(s.resetUtc) : -1;
                renewAttempts = duration = 0;
                renewBaseline = -1;
                s.lastRenew.clear();
                nextQuota = 0;
                if (s.quotaKnown && s.remaining > 0) {
                    scheduleRenewal();
                    if (s.nextRenew == 0)
                        nextPoll = now;
                }
                return finish(text("Connected", "Подключено"));
            }
            if (tick && !o.autoConnect)
                startup = false;
            debug << "connect=" << (s.paused ? "paused" : awaitingLogin ? "unconfirmed" : "idle") << ' ';
            if (sessionEnded)
                return finish(text("Session ended", "Сессия завершена"));
            if (awaitingLogin)
                return fail("Previous connection unconfirmed", "Предыдущее подключение не подтверждено");
            if (action == Action::Renew)
                return fail("No active session", "Нет активной сессии");
            return finish();
        }

        if (s.remaining <= 0) {
            renewal = "invalid_timer";
            if (action == Action::Renew || s.remaining == 0)
                return fail("Check the session timer", "Проверьте таймер сессии");
            return finish();
        }
        const int threshold = scheduleRenewal();
        debug << "renewLeadSec=" << threshold << ' ';
        if (renewBaseline >= 0 && s.remaining > renewBaseline - (measured - renewBaselineAt) + 2) {
            renewal = "confirmed";
            s.lastRenew = formatNow("%H:%M:%S");
            renewAttempts = 0;
            renewBaseline = -1;
            return finish(text("Session renewed", "Сессия продлена"));
        }
        if (renewBaseline >= 0 && now < renewAt) {
            renewal = "checking";
            nextPoll = (std::min)(nextPoll, now + 5);
            return finish(text("Checking renewal", "Проверка продления"));
        }
        if (action == Action::Renew || (tick && s.nextRenew == 0 && now >= retryAt)) {
            if (action == Action::Renew)
                renewAttempts = 0;
            if (renewAttempts >= 4) {
                renewal = "retry_limit";
                return fail("Renew failed. Check manually", "Продление не удалось. Проверьте вручную");
            }
            renewal = "rechecking";
            auto id = s.sessionId;
            auto verifiedCarrier = observeSession();
            if (!s.connected || s.sessionId != id || s.remaining <= 0 ||
                (verifiedCarrier && verifiedCarrier != s.carrierId) ||
                idOf(api.get("Carrier/CurrentCarrierId")) != s.carrierId)
                return fail("Session changed", "Сессия изменилась");
            scheduleRenewal();
            if (action != Action::Renew && s.remaining > threshold) {
                renewal = "already_updated";
                return finish(text("Timer already updated", "Таймер уже обновлён"));
            }
            ++renewAttempts;
            debug << "renewAttempt=" << renewAttempts << ' ';
            renewal = "posting";
            renewBaseline = s.remaining;
            renewBaselineAt = measured;
            const auto postAt = timeNow();
            renewAt = postAt + 15;
            nextPoll = postAt + 5;
            auto reply = api.post("Internet/Login/Renew", {{"ipAddress", r.localIp}});
            if (!accepted(reply)) {
                if (reply.status <= 0 || reply.status >= 500)
                    throw Failure{reply.status};
                // A definite quota or account rejection needs intervention.
                // A 2xx alone is still not proof of a longer session.
                if (reply.status >= 400 && reply.status < 500)
                    renewAttempts = 4;
                renewal = "rejected";
                return fail("Renewal not confirmed", "Продление не подтверждено");
            }
            renewal = "sent";
            return finish(text("Renew request sent", "Запрос продления отправлен"));
        }
        return finish();
    } catch (const Failure& f) {
        debug << "failureStatus=" << f.status << ' ';
        if (f.status == 0)
            outage = seenSession != 0;
        if (f.status == 401) {
            cleared();
            if (signedInNow) {
                stopLogin();
                s.loginFailed = true;
                return fail("Automatic sign-in stopped. Sign in manually", "Автовход остановлен. Войдите вручную");
            }
        }
        if (f.status <= 0 || f.status >= 500)
            s.reachable = false;
        s.quotaKnown = s.ownerKnown = s.devicesKnown = false;
        s.remaining = s.nextRenew = -1;
        backoff();
        if (f.status == 0)
            return fail("Server unavailable", "Сервер недоступен");
        if (f.status == -1)
            return fail("Unexpected server response", "Неожиданный ответ сервера");
        return finish(text("Request failed. HTTP ", "Ошибка запроса. HTTP ") + std::to_string(f.status), true);
    } catch (...) {
        debug << "failure=exception ";
        s.quotaKnown = s.ownerKnown = s.devicesKnown = false;
        s.remaining = s.nextRenew = -1;
        backoff();
        return fail("Could not process response", "Не удалось обработать ответ");
    }
}
} // namespace quota
