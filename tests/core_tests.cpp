#include "core.h"
#include <nlohmann/json.hpp>
#include <iostream>
#include <stdexcept>
#include <string>
#include <vector>

namespace {
using namespace quota;
using Json = nlohmann::json;
#define CHECK(x)                                                                                                  \
    do {                                                                                                          \
        if (!(x))                                                                                                 \
            throw std::runtime_error("check failed at line " + std::to_string(__LINE__) + ": " #x);               \
    } while (false)

struct Fixture {
    Id now = 100, current = 310001;
    Core core{[this] { return now; }};
    Request req;
    Id session = 90000000001234, binding = 0;
    int seconds = 3550, stopReason = 4, maxDevices = 2;
    std::string started = "2026-12-22T02:59:10Z", ended = "2026-12-22T03:01:00Z";
    std::string periodStart = "2026-12-22T00:00:00Z", serverNow = "2026-12-22T03:00:00Z",
                periodEnd = "2026-12-23T00:00:00Z";
    double mb = 15.5, limit = 1536;
    bool auth = true, online = true, foreign = false, missing = false, switchId = false;
    bool foreignAfterQuota = false, walletDenied = false, limitUnknown = false, unavailable = false;
    int shipRequests = 0, quotaRequests = 0;
    bool usageTimeout = false, shipOffline = false;
    int usageDelay = 0, activeDelay = 0, usageStatus = 200;
    std::string additionalIp;
    bool wrongPost = false, emptyProviders = false, rejectDisconnect = false;
    Response daily{200, R"({"carrierUsage":{"310001":[{"date":"2026-12-21T00:00:00Z","megabyteUsage":2.5}]}})"};
    Response signIn{200, "true"}, connect{200, "true"}, passwordChange{200, "true"};
    std::vector<std::string> posts;
    std::string unexpected;
    Fixture() {
        req.localIp = "192.0.2.57";
        req.username = "test@example.invalid";
        req.password = "test";
        req.trustedShip = run(Action::Probe).shipKey;
        CHECK(!req.trustedShip.empty());
    }
    Snapshot run(Action action) {
        req.action = action;
        auto s = core.run(req, [&](const auto& m, const auto& p, const auto& b) { return serve(m, p, b); });
        CHECK(unexpected.empty() && !wrongPost);
        req.paused = s.paused;
        req.loggedOut = s.loggedOut;
        return s;
    }
    Response serve(const std::string& verb, const std::string& url, const std::string& body) {
        if (!url.starts_with("/api/v1/"))
            unexpected = url;
        auto path = url.substr(8);
        auto ok = [](Json data) { return Response{200, data.dump()}; };
        if (verb == "POST") {
            posts.push_back(path);
            if (path == "Authentication/Login") {
                auth = signIn.status == 200;
                return signIn;
            }
            if (path == "Authentication/Logout") {
                auth = false;
                return ok(true);
            }
            if (path == "Password/Change")
                return passwordChange;
            if (path == "Internet/Login") {
                wrongPost = body != R"({"ipAddress":""})";
                online = connect.status == 200;
                return connect;
            }
            if (path == "Internet/Login/Renew") {
                wrongPost = body != R"({"ipAddress":"192.0.2.57"})";
                return ok(true);
            }
            if (path == "Internet/Login/Logout?ipAddress=" + req.localIp) {
                if (rejectDisconnect)
                    return {503, ""};
                online = false;
                return ok(true);
            }
        }
        if (path == "Ship") {
            ++shipRequests;
            if (shipOffline)
                return {503, {}};
            if (unavailable)
                return {0, ""};
            return ok({{"name", "Test"}, {"id", 1}, {"serial", "fake"}, {"version", "5.06.004"}});
        }
        if (path == "Authentication/IsLoggedIn")
            return ok(auth);
        if (path == "Account/AccountInfo")
            return ok({{"email", "Test@example.invalid"}, {"webmailAccess", {{"access", true}}}});
        Json device = {{"id", session},        {"ipAddress", req.localIp},
                       {"status", 0},          {"remainingTimeSec", seconds},
                       {"logonTime", started}, {"logoutTime", nullptr}};
        if (binding)
            device["carrierVesselId"] = binding;
        if (path == "Internet/Login/IsLoggedIn")
            return online && !foreign ? ok(session) : ok(false);
        if (path == "Internet/Login/IsSomeoneLoggedIn") {
            if (!online)
                return ok(false);
            if (missing)
                return ok(Json::object());
            return ok({{"loginInfo", device},
                       {"userInfo", {{"email", foreign ? "other@example.invalid" : req.username}}}});
        }
        if (path == "Internet/Login/Active") {
            now += activeDelay;
            auto list = online && !foreign ? Json::array({device}) : Json::array();
            if (!additionalIp.empty()) {
                device["ipAddress"] = additionalIp;
                device["id"] = session + 1;
                list.push_back(device);
            }
            return ok(list);
        }
        if (path == "Internet/Login/" + std::to_string(session)) {
            device["status"] = stopReason;
            device["logoutTime"] = ended;
            device["remainingTimeSec"] = nullptr;
            return ok(device);
        }
        Json carrier = {{"id", current}, {"description", "Starlink"}};
        if (path == "Carrier/CurrentCarrier")
            return ok(carrier);
        if (path == "Carrier/CurrentCarrierId") {
            if (foreignAfterQuota)
                foreign = online = true;
            return ok(current + int(switchId));
        }
        if (path == "Carrier/Available")
            return ok(emptyProviders ? Json::array() : Json::array({carrier}));
        if (path == "Internet/Quota/Overview") {
            ++quotaRequests;
            return ok({{"mbQuotaEnabled", true},
                       {"timeQuotaEnabled", false},
                       {"quotaCurrency", "USD"},
                       {"maxNumberOfDevices", limitUnknown ? Json(nullptr) : Json(maxDevices)}});
        }
        if (path == "Internet/Quota/Carrier?carrierId=" + std::to_string(current))
            return ok({{"carrierId", current},
                       {"freeQuota", limit},
                       {"periodName", "Day"},
                       {"periodDetails",
                        {{"periodStart", periodStart}, {"currentTime", serverNow}, {"periodEnd", periodEnd}}}});
        if (path == "Internet/Traffic/Me/Quota?methodId=" + std::to_string(current)) {
            now += usageDelay;
            if (usageTimeout)
                return {0, {}, true};
            if (usageStatus != 200)
                return {usageStatus, {}};
            return ok({{"carrierId", current}, {"freeQuotaUsed", mb}, {"userBalance", 0}});
        }
        if (path == "Internet/Traffic/Me/DailyUsage")
            return daily;
        if (path.starts_with("Internet/Quota/Transactions?fromDate=") && walletDenied)
            return {403, ""};
        if (path.starts_with("Internet/Quota/Transactions?fromDate="))
            return {200, R"([{"timestamp":"2026-12-20","type":"Purchase","topUpValue":4}])"};
        unexpected = verb + " " + url;
        return {404, ""};
    }
};
void testOwnership() {
    Fixture f;
    f.req.trustedShip = "other";
    CHECK(!f.run(Action::Login).trusted && f.posts.empty());
    f.req.trustedShip = f.run(Action::Probe).shipKey;
    CHECK(f.run(Action::Login).authenticated);
    f.foreign = true;
    f.mb = 1536;
    for (auto a : {Action::Connect, Action::Renew, Action::Disconnect, Action::Tick, Action::Usage}) {
        auto s = f.run(a);
        CHECK(s.foreign && !s.connected && f.posts.empty());
    }
    f.foreign = false;
    f.missing = true;
    CHECK(!f.run(Action::Connect).ownerKnown && f.posts.empty());
    f.missing = false;
    f.req.deviceIp = f.req.localIp;
    f.req.deviceId = f.session - 1;
    CHECK(f.run(Action::DisconnectDevice).error && f.posts.empty());
}
void testSession() {
    auto history = [](Response response, DailyStatus expected, size_t rows = 0) {
        Fixture account;
        account.daily = response;
        auto usage = account.run(Action::Usage);
        CHECK(usage.authenticated && usage.ownerKnown && usage.quotaKnown && usage.carriers.size() == 1);
        const auto& carrier = usage.carriers.front();
        CHECK(carrier.days.size() == rows && carrier.dailyStatus == expected &&
              carrier.dailyHttp == response.status && carrier.used == account.mb);
    };
    history({200, R"({"carrierUsage":{"310001":[]}})"}, DailyStatus::Empty);
    history({200, R"({"carrierUsage":{"999":[]}})"}, DailyStatus::Missing);
    history({204, ""}, DailyStatus::Missing);
    history({403, ""}, DailyStatus::Unavailable);
    history({0, ""}, DailyStatus::Unavailable);
    history({200, "bad json"}, DailyStatus::Invalid);
    history({200, R"({"carrierUsage":{"310001":[{"date":"2026-02-31","megabyteUsage":2}]}})"},
            DailyStatus::Invalid);
    Fixture empty;
    empty.emptyProviders = true;
    auto noProviders = empty.run(Action::Usage);
    CHECK(noProviders.usageLoaded && noProviders.carriers.empty());
    history({200, R"({"carrierUsage":{"310001":[null,{"date":"2026-12-01","megabyteUsage":0}]}})"},
            DailyStatus::Partial, 1);
    Fixture f;
    auto s = f.run(Action::Usage);
    CHECK(s.connected && s.sessionId == f.session && s.devices.size() == 1);
    CHECK(s.webmail && s.quotaKnown && s.limit == 1536 && s.used == 15.5 && s.maxDevices == 2);
    CHECK(s.resetSeconds == 75600 && s.nextRenew == 3250 && s.provider == "Starlink");
    CHECK(s.carriers.size() == 1 && s.carriers[0].days.size() == 1 && s.carriers[0].days[0].mb == 2.5);
    CHECK(f.run(Action::Wallet).transactions.at(0).amount == 4);
    f.now += 3250;
    f.seconds = 300;
    CHECK(f.run(Action::Tick).lastRenew.empty());
    CHECK(f.posts.size() == 1 && f.posts.front() == "Internet/Login/Renew");
    f.now += 5;
    f.seconds -= 5;
    CHECK(f.run(Action::Tick).lastRenew.empty() && f.posts.size() == 1);
    f.now += 5;
    f.seconds = 3595;
    CHECK(!f.run(Action::Tick).lastRenew.empty() && f.posts.size() == 1);
    const auto stopped = f.run(Action::Disconnect);
    CHECK(stopped.paused && !f.online && stopped.acceptedStop == f.session);
    f.req.options.autoConnect = true;
    f.now += 60;
    CHECK(!f.run(Action::Tick).connected && f.posts.size() == 2);
    auto connected = f.run(Action::Connect);
    CHECK(connected.connected && connected.nextRenew >= 0 && !f.req.paused && f.posts.size() == 3);
    f.req.disconnectOnLogout = false;
    CHECK(f.run(Action::Logout).loggedOut && f.online && !f.auth && f.posts.size() == 4);
}
void testQuota() {
    Fixture f;
    f.req.options.reserveMB = 10;
    f.mb = 1525.99;
    CHECK(!f.run(Action::Tick).quotaBlocked && f.posts.empty());
    f.now += 5;
    f.mb = 1526;
    CHECK(f.run(Action::Tick).quotaBlocked && !f.online && f.posts.size() == 1);
    CHECK(f.run(Action::Renew).quotaBlocked && f.posts.size() == 1);
    f.mb = 0;
    f.now += 300;
    CHECK(f.run(Action::Tick).quotaBlocked && !f.online && f.posts.size() == 1);
    f.periodStart = f.periodEnd;
    f.periodEnd = "2026-12-24T00:00:00Z";
    f.now += 300;
    CHECK(f.run(Action::Tick).quotaBlocked && f.posts.size() == 1); // Server still in the old day.
    f.serverNow = "2026-12-23T00:00:01Z";
    ++f.current;
    f.now += 300;
    CHECK(!f.run(Action::Tick).connected && f.posts.size() == 1); // Different channel.
    --f.current;
    f.now += 90;
    f.mb = 1536;
    CHECK(f.run(Action::Tick).quotaBlocked && f.posts.size() == 1);
    f.mb = 0;
    f.now += 300;
    CHECK(f.run(Action::Tick).connected && f.posts.size() == 2);
    f.current++;
    f.mb = 1536;
    f.now += 90;
    CHECK(f.run(Action::Tick).quotaBlocked && f.posts.size() == 2);
    f.now += 15;
    CHECK(f.run(Action::Tick).connected && f.posts.size() == 2);
    Fixture switched;
    switched.switchId = true;
    switched.mb = 1536;
    CHECK(!switched.run(Action::Tick).quotaKnown && switched.posts.empty());
    switched.switchId = false;
    ++switched.current;
    switched.mb = 1;
    switched.now += 5;
    CHECK(switched.run(Action::Tick).quotaKnown && switched.posts.empty());

    Fixture roaming;
    CHECK(roaming.run(Action::Tick).quotaKnown);
    ++roaming.current;
    roaming.limit = 10000;
    roaming.mb = 2;
    roaming.now += 15;
    auto vsat = roaming.run(Action::Tick);
    CHECK(vsat.connected && vsat.quotaKnown && vsat.limit - vsat.used == 9998 &&
          vsat.nextRenew > 0 && !vsat.error && roaming.posts.empty());
    roaming.mb = 10000;
    for (int i = 0; i < 2; ++i) {
        roaming.now += 60;
        auto depleted = roaming.run(Action::Tick);
        CHECK(depleted.connected && depleted.quotaKnown && depleted.quotaBlocked &&
              depleted.nextRenew < 0 && roaming.posts.empty());
    }
    --roaming.current;
    roaming.limit = 1536;
    roaming.mb = 1;
    roaming.now += 5;
    auto recovered = roaming.run(Action::Tick);
    CHECK(recovered.quotaKnown && recovered.limit == 1536 && recovered.nextRenew > 0 && roaming.posts.empty());
    roaming.binding = roaming.current + 1;
    CHECK(!roaming.run(Action::Refresh).quotaKnown && roaming.posts.empty());
    roaming.binding = roaming.current;
    CHECK(roaming.run(Action::Refresh).quotaKnown && roaming.posts.empty());

    Fixture renew;
    CHECK(renew.run(Action::Tick).quotaKnown);
    ++renew.current;
    renew.seconds = 200;
    renew.now += 15;
    auto due = renew.run(Action::Tick);
    CHECK(due.quotaKnown && due.connected && renew.posts.size() == 1 &&
          renew.posts.front() == "Internet/Login/Renew");

    Fixture bound;
    CHECK(bound.run(Action::Tick).quotaKnown);
    bound.binding = bound.current;
    CHECK(bound.run(Action::Refresh).quotaKnown);
    bound.binding = 0;
    ++bound.current;
    CHECK(!bound.run(Action::Refresh).quotaKnown && bound.posts.empty());
    bound.binding = bound.current;
    CHECK(bound.run(Action::Refresh).quotaKnown && bound.posts.empty());

    Fixture stoppedOnVsat;
    CHECK(stoppedOnVsat.run(Action::Tick).quotaKnown);
    ++stoppedOnVsat.current;
    CHECK(stoppedOnVsat.run(Action::Refresh).quotaKnown);
    stoppedOnVsat.online = false;
    stoppedOnVsat.stopReason = 2;
    CHECK(stoppedOnVsat.run(Action::Refresh).quotaBlocked);
    CHECK(stoppedOnVsat.run(Action::Connect).quotaBlocked && stoppedOnVsat.posts.empty());

    Fixture uncertain;
    uncertain.switchId = true;
    CHECK(!uncertain.run(Action::Tick).quotaKnown);
    uncertain.switchId = uncertain.online = false;
    uncertain.stopReason = 2;
    uncertain.now += 5;
    CHECK(uncertain.run(Action::Tick).quotaBlocked && uncertain.posts.empty());
    CHECK(uncertain.run(Action::Connect).quotaBlocked && uncertain.posts.empty());
    uncertain.periodStart = uncertain.periodEnd;
    uncertain.periodEnd = "2026-12-24T00:00:00Z";
    uncertain.serverNow = "2026-12-23T00:00:01Z";
    CHECK(uncertain.run(Action::Connect).connected && uncertain.posts.size() == 1);

    Fixture stopped;
    stopped.binding = stopped.current;
    CHECK(stopped.run(Action::Tick).quotaKnown);
    ++stopped.current;
    stopped.periodEnd = "2026-12-22T04:00:00Z";
    CHECK(!stopped.run(Action::Refresh).quotaKnown);
    --stopped.current;
    stopped.online = false;
    stopped.stopReason = 3;
    stopped.periodStart = stopped.periodEnd;
    stopped.serverNow = "2026-12-22T04:30:00Z";
    stopped.periodEnd = "2026-12-23T00:00:00Z";
    stopped.now += 5;
    CHECK(stopped.run(Action::Tick).quotaBlocked && stopped.posts.empty());
}
void testMeasurementSources() {
    Fixture f;
    auto first = f.run(Action::Tick);
    CHECK(first.devicesRead && first.carrierRead && first.quotaRead && first.quotaKnown && first.devicesKnown);
    CHECK(!f.core.countdown().quotaRead && !f.core.countdown().devicesRead);
    auto skipped = f.run(Action::Tick);
    CHECK(!skipped.devicesRead && !skipped.quotaRead);
    f.now += 15;
    auto cached = f.run(Action::Tick);
    CHECK(cached.devicesRead && cached.quotaKnown && !cached.quotaRead && f.quotaRequests == 1);
    f.unavailable = true;
    auto offline = f.run(Action::Refresh);
    CHECK(!offline.devicesRead && !offline.carrierRead && !offline.quotaRead && !offline.devicesKnown);
    f.unavailable = false;
    auto recovered = f.run(Action::Refresh);
    CHECK(recovered.devicesRead && recovered.quotaRead && f.quotaRequests == 2);
    f.additionalIp = "2001:0DB8:0::2";
    auto mixed = f.run(Action::Refresh);
    CHECK(mixed.devicesRead && mixed.devices.size() == 2 && mixed.devices[1].ip == "2001:db8::2");
    CHECK(mixed.connected && mixed.sessionId == f.session && f.posts.empty());
    f.additionalIp = "2001:db8::1/64";
    CHECK(!f.run(Action::Refresh).devicesKnown);
}
void testQuotaPolling() {
    Fixture idle;
    idle.online = false;
    idle.mb = idle.limit;
    idle.unavailable = true;
    CHECK(idle.run(Action::Tick).debug.find("retryInSec=5") != std::string::npos);
    idle.now += 5;
    idle.unavailable = false;
    auto stopped = idle.run(Action::Tick);
    CHECK(stopped.quotaBlocked && stopped.debug.find("pollInSec=300") != std::string::npos);
    const int requests = idle.shipRequests;
    idle.now += 299;
    CHECK(!idle.core.due() && !idle.run(Action::Tick).changed && idle.shipRequests == requests);
    ++idle.now;
    CHECK(idle.core.due() && idle.run(Action::Tick).quotaBlocked && idle.quotaRequests == 2);
    idle.unavailable = true;
    idle.now += 300;
    CHECK(idle.run(Action::Tick).debug.find("retryInSec=5") != std::string::npos);

    Fixture reset;
    reset.periodEnd = "2026-12-22T03:00:20Z";
    reset.mb = reset.limit;
    CHECK(reset.run(Action::Tick).quotaBlocked && !reset.online);
    reset.now += 19;
    CHECK(!reset.core.due());
    reset.periodStart = reset.serverNow = reset.periodEnd;
    reset.periodEnd = "2026-12-23T00:00:00Z";
    reset.mb = 0;
    ++reset.now;
    CHECK(reset.core.due() && reset.run(Action::Tick).connected && reset.posts.size() == 2);

    Fixture denied;
    denied.online = false;
    denied.connect = {400, R"({"detail":"MB quota exceeded"})"};
    CHECK(denied.run(Action::Connect).quotaBlocked);
    denied.now += 299;
    CHECK(!denied.core.due() && denied.run(Action::Refresh).quotaBlocked && denied.quotaRequests == 2);
    ++denied.current;
    denied.core.refreshSoon();
    CHECK(denied.run(Action::Tick).carrierId == denied.current && denied.posts.size() == 1);
    denied.connect = {200, "true"};
    CHECK(denied.run(Action::Connect).connected && denied.posts.size() == 2);

    Fixture live;
    live.req.options.protectWallet = false;
    live.seconds = 200;
    live.mb = live.limit;
    CHECK(live.run(Action::Tick).quotaBlocked);
    live.now += 15;
    CHECK(live.run(Action::Tick).changed && live.quotaRequests == 1);
    live.now += 285;
    CHECK(live.run(Action::Tick).quotaBlocked && live.quotaRequests == 2 && live.posts.empty());
    ++live.current;
    live.mb = 0;
    live.seconds = 3550;
    live.now += 5;
    CHECK(!live.run(Action::Tick).quotaBlocked && live.quotaRequests == 3);

    Fixture recovered;
    recovered.unavailable = true;
    for (int delay : {5, 15, 30, 60, 120}) {
        CHECK(recovered.run(Action::Tick).error);
        recovered.now += delay;
    }
    CHECK(recovered.run(Action::Tick).debug.find("retryInSec=300") != std::string::npos);
    recovered.unavailable = false;
    recovered.mb = recovered.limit;
    CHECK(recovered.run(Action::Refresh).quotaBlocked && recovered.posts.empty());
    recovered.now += 5;
    CHECK(recovered.core.due() && !recovered.run(Action::Tick).connected && recovered.posts.size() == 1);

    Fixture deniedHistory;
    deniedHistory.mb = deniedHistory.limit;
    deniedHistory.rejectDisconnect = deniedHistory.walletDenied = true;
    CHECK(deniedHistory.run(Action::Tick).error && deniedHistory.posts.size() == 1);
    deniedHistory.now += 4;
    CHECK(deniedHistory.run(Action::Wallet).error);
    deniedHistory.rejectDisconnect = false;
    ++deniedHistory.now;
    CHECK(deniedHistory.core.due() && !deniedHistory.run(Action::Tick).connected && deniedHistory.posts.size() == 2);

    Fixture early;
    early.mb = early.limit;
    early.rejectDisconnect = true;
    CHECK(early.run(Action::Tick).error && early.posts.size() == 1);
    early.now += 4;
    early.unavailable = true;
    CHECK(early.run(Action::Refresh).debug.find("retryInSec=1") != std::string::npos);
    early.unavailable = early.rejectDisconnect = false;
    ++early.now;
    CHECK(early.core.due() && !early.run(Action::Tick).connected && early.posts.size() == 2);

    Fixture mixed;
    mixed.mb = mixed.limit;
    mixed.rejectDisconnect = true;
    CHECK(mixed.run(Action::Tick).error && mixed.posts.size() == 1);
    mixed.now += 5;
    mixed.unavailable = true;
    CHECK(mixed.run(Action::Tick).debug.find("retryInSec=15") != std::string::npos);
    mixed.unavailable = mixed.rejectDisconnect = false;
    CHECK(mixed.run(Action::Refresh).quotaBlocked);
    mixed.now += 5;
    CHECK(mixed.core.due() && !mixed.run(Action::Tick).connected && mixed.posts.size() == 2);

    Fixture wallet;
    wallet.mb = wallet.limit;
    wallet.rejectDisconnect = true;
    CHECK(wallet.run(Action::Tick).error && wallet.posts.size() == 1);
    wallet.now += 4;
    CHECK(!wallet.core.due() && wallet.run(Action::Refresh).quotaBlocked);
    ++wallet.now;
    CHECK(wallet.core.due() && wallet.run(Action::Tick).error && wallet.posts.size() == 2);
    wallet.now += 14;
    CHECK(!wallet.core.due());
    ++wallet.now;
    wallet.rejectDisconnect = false;
    CHECK(wallet.run(Action::Tick).quotaBlocked && !wallet.online && wallet.posts.size() == 3);
    wallet.now += 299;
    CHECK(!wallet.core.due());
}
void testDebugTrace() {
    Fixture f;
    f.auth = false;
    f.req.russian = true;
    f.req.password = "secret-debug-password";
    auto s = f.run(Action::Tick);
    CHECK(s.debug.find("session=own") != std::string::npos);
    CHECK(s.debug.find("carrier=310001") != std::string::npos);
    CHECK(s.debug.find("quotaCheck=confirmed") != std::string::npos);
    CHECK(s.debug.find("channel=inferred") != std::string::npos);
    CHECK(s.debug.find("renew=scheduled nextRenewSec=3250") != std::string::npos);
    CHECK(s.debug.find("pollInSec=15") != std::string::npos);
    for (const auto& value : {f.req.localIp, f.req.username, f.req.password, std::to_string(f.session), s.email,
                              s.vessel, s.provider, s.resetUtc, s.version, s.shipKey})
        CHECK(!value.empty() && s.debug.find(value) == std::string::npos);
    CHECK(s.debug.find_first_of("/\r\n") == std::string::npos);
    CHECK(f.core.countdown().debug.empty() && f.run(Action::Tick).debug.empty());
    f.now += 15;
    CHECK(f.run(Action::Tick).debug.find("quotaCheck=cached") != std::string::npos);

    f.switchId = true;
    s = f.run(Action::Refresh);
    CHECK(s.debug.find("gateway=310002 quotaCheck=gateway_changed") != std::string::npos);
    CHECK(s.debug.find("renew=quota_unknown") != std::string::npos);
    CHECK(s.debug.find("pollInSec=5") != std::string::npos);
    f.switchId = false;
    ++f.current;
    s = f.run(Action::Refresh);
    CHECK(s.quotaKnown && s.debug.find("channel=gateway") != std::string::npos);
    f.binding = f.current - 1;
    s = f.run(Action::Refresh);
    CHECK(s.debug.find("channel=mismatch") != std::string::npos);
    CHECK(s.debug.find("renew=channel_mismatch") != std::string::npos);
    --f.current;
    f.periodEnd = f.serverNow;
    CHECK(f.run(Action::Refresh).debug.find("quotaCheck=period_expired") != std::string::npos);
    f.periodEnd = "2026-12-23T00:00:00Z";
    f.mb = -1;
    CHECK(f.run(Action::Refresh).debug.find("quotaCheck=invalid_usage") != std::string::npos);
    f.unavailable = true;
    s = f.run(Action::Refresh);
    CHECK(s.debug.find("failureStatus=0") != std::string::npos);
    CHECK(s.debug.find("retryInSec=5") != std::string::npos);
    CHECK(s.debug.find("quotaCheck=") == std::string::npos);
}
void testExpectedSession() {
    for (auto action : {Action::Disconnect, Action::Renew, Action::Logout}) {
        for (bool absent : {false, true}) {
            Fixture f;
            f.req.deviceId = f.run(Action::Refresh).sessionId;
            ++f.session;
            f.online = !absent;
            CHECK(f.run(action).error && f.posts.empty());
        }
    }
    Fixture f;
    f.req.deviceId = f.session;
    CHECK(!f.run(Action::Renew).error && f.posts.size() == 1);
    CHECK(!f.run(Action::Logout).error && !f.online && !f.auth && f.posts.size() == 3);
}
void testStartupOptions() {
    for (bool login : {false, true}) {
        for (bool connect : {false, true}) {
            Fixture f;
            f.auth = f.online = false;
            f.req.options.autoLogin = login;
            f.req.options.autoConnect = connect;
            auto s = f.run(Action::Tick);
            CHECK(s.authenticated == login && s.connected == (login && connect));
            CHECK(f.posts.size() == (login ? (connect ? 2u : 1u) : 0u));
            if (login)
                CHECK(f.posts.front() == "Authentication/Login");
            if (login && connect)
                CHECK(f.posts.back() == "Internet/Login");
        }
    }
}
void testLoginGuards() {
    for (int code : {0, 408, 429, 503}) {
        Fixture f;
        f.auth = false;
        f.signIn = {code, ""};
        auto failed = f.run(Action::Tick);
        CHECK(failed.error && !failed.loggedOut && !failed.loginFailed && f.posts.size() == 1);
        f.signIn = {200, "true"};
        if (code == 429) {
            f.now += 299;
            f.core.refreshSoon();
            CHECK(!f.run(Action::Tick).authenticated && f.posts.size() == 1);
            ++f.now;
        } else
            f.now += 5;
        CHECK(f.run(Action::Tick).authenticated && f.posts.size() == 2);
    }
    for (int reason : {4, 5}) {
        Fixture pending;
        pending.req.options.afterServer = true;
        CHECK(pending.run(Action::Refresh).connected);
        pending.core.networkLost();
        pending.online = false;
        pending.stopReason = reason;
        pending.limitUnknown = true;
        CHECK(!pending.run(Action::Tick).connected && pending.posts.empty());
        pending.limitUnknown = false;
        pending.req.options.autoReconnect = reason != 5;
        pending.req.options.afterServer = reason != 4;
        pending.now += 90;
        CHECK(!pending.run(Action::Tick).connected && pending.posts.empty());
    }
    for (bool automatic : {false, true}) {
        Fixture login;
        login.auth = login.online = false;
        login.req.options.autoLogin = login.req.options.remember = false;
        login.req.options.autoConnect = automatic;
        CHECK(login.run(Action::Connect).signInRequired && login.posts.empty());
        login.req.loggedOut = login.req.paused = true;
        login.req.connectAfterLogin = login.req.requirePasswordCheck = true;
        auto joined = login.run(Action::Login);
        CHECK(joined.authenticated && joined.connected && !joined.paused && !joined.signInRequired);
        CHECK(login.posts.size() == 2 && login.posts[0] == "Authentication/Login" && login.posts[1] == "Internet/Login");
        login.now += 60;
        CHECK(login.run(Action::Tick).connected && login.posts.size() == 2);
    }
    auto loginAndConnect = [](Fixture& login) {
        login.auth = false;
        login.req.connectAfterLogin = login.req.requirePasswordCheck = true;
        return login.run(Action::Login);
    };
    Fixture online;
    CHECK(loginAndConnect(online).connected && online.posts.size() == 1);
    Fixture rejected;
    rejected.online = false;
    rejected.signIn = {403, "false"};
    CHECK(loginAndConnect(rejected).loginFailed && rejected.posts.size() == 1);
    Fixture exhausted;
    exhausted.online = false;
    exhausted.mb = exhausted.limit;
    CHECK(loginAndConnect(exhausted).quotaBlocked && exhausted.posts.size() == 1);
    Fixture unread;
    unread.online = false;
    unread.usageTimeout = true;
    CHECK(!loginAndConnect(unread).quotaKnown && unread.posts.size() == 1);
    Fixture foreignOwner;
    foreignOwner.foreign = true;
    CHECK(loginAndConnect(foreignOwner).foreign && foreignOwner.posts.size() == 1);
    Fixture untrusted;
    untrusted.online = false;
    untrusted.req.trustedShip.clear();
    CHECK(!loginAndConnect(untrusted).trusted && untrusted.posts.empty());
    Fixture unanswered;
    unanswered.online = false;
    unanswered.connect = {0, ""};
    CHECK(loginAndConnect(unanswered).error && unanswered.posts.size() == 2);
    unanswered.now += 90;
    unanswered.run(Action::Tick);
    CHECK(unanswered.posts.size() == 2);
    Fixture existing;
    existing.req.requirePasswordCheck = true;
    auto blocked = existing.run(Action::Login);
    CHECK(blocked.loggedOut && !blocked.authenticated && existing.posts.empty());
    existing.auth = false;
    CHECK(existing.run(Action::Login).authenticated && existing.posts.size() == 1);
    Fixture f;
    f.online = f.auth = false;
    f.req.options.autoConnect = true;
    f.signIn = {200, R"({"success":false})"};
    CHECK(f.run(Action::Tick).loginFailed && f.posts.size() == 1);
    // A stale GUI request and an existing cookie cannot clear the rejection.
    f.req.loggedOut = false;
    f.now += 90;
    CHECK(f.run(Action::Tick).loggedOut && f.posts.size() == 1);
    f.req.loggedOut = false;
    CHECK(f.run(Action::Refresh).loggedOut && f.posts.size() == 1);
    CHECK(f.run(Action::Login).authenticated);
    f.now += 90;
    CHECK(!f.run(Action::Tick).connected && f.posts.size() == 1);
    Fixture noRemember;
    noRemember.auth = false;
    noRemember.req.options.remember = false;
    CHECK(noRemember.run(Action::Login).authenticated);
    noRemember.auth = false;
    noRemember.now += 90;
    CHECK(!noRemember.run(Action::Tick).authenticated && noRemember.posts.size() == 1);
    Fixture change;
    change.req.newPassword = "test2";
    for (auto body : {"", "null", "false", "1", "{}", R"({"ok":true})", R"({"success":false})",
                      R"({"success":true,"error":"failed"})", R"({"errors":{"password":"invalid"}})"}) {
        change.passwordChange = {200, body};
        auto s = change.run(Action::ChangePassword);
        CHECK(s.error && !s.passwordChanged);
    }
    change.passwordChange = {200, R"({"success":true})"};
    CHECK(change.run(Action::ChangePassword).passwordChanged);
    change.passwordChange = {204, ""};
    CHECK(change.run(Action::ChangePassword).passwordChanged);
}
void testExpiryAndCountdown() {
    // CS 5.06.004 returned OtherReason two seconds after the scheduled end.
    for (bool keepAlive : {false, true}) {
        Fixture expiry;
        expiry.started = "2026-12-22T03:09:33Z";
        expiry.ended = "2026-12-22T04:09:35Z";
        expiry.seconds = 3600;
        expiry.req.options.keepAlive = keepAlive;
        expiry.req.options.autoConnect = true;
        CHECK(expiry.run(Action::Refresh).connected);
        expiry.now += 3602;
        expiry.online = false;
        expiry.stopReason = 5;
        CHECK(!expiry.run(Action::Tick).connected && expiry.posts.empty());
        expiry.now += 60;
        CHECK(!expiry.run(Action::Tick).connected && expiry.posts.empty());
    }
    Fixture f;
    CHECK(Core{}.due());
    const auto s = f.run(Action::Refresh);
    f.now += 7;
    auto display = f.core.countdown();
    CHECK(!f.core.due() && !display.changed && display.remaining == s.remaining - 7);
    CHECK(display.nextRenew == s.nextRenew - 7 && display.resetSeconds == s.resetSeconds - 7);
    f.now += 8;
    CHECK(f.core.due() && f.core.countdown().remaining == s.remaining - 15);
    for (int lifetime : {-1, 30, 31}) {
        Fixture lost;
        lost.req.options.keepAlive = false;
        lost.seconds = lifetime;
        CHECK(lost.run(Action::Refresh).connected);
        lost.core.networkLost();
        lost.now += 30;
        lost.online = false;
        lost.stopReason = 5;
        CHECK(lost.core.due());
        CHECK(lost.run(Action::Tick).connected == (lifetime > 30));
        CHECK(lost.posts.size() == (lifetime > 30 ? 1u : 0u));
    }
}
void testAuth() {
    Fixture f;
    f.auth = false;
    f.signIn = {400, "Bad login"};
    CHECK(f.run(Action::Tick).loginFailed);
    f.now += 500;
    CHECK(f.run(Action::Tick).loggedOut && f.posts.size() == 1);
    f.signIn = {401, "UserMustChangePassword"};
    CHECK(f.run(Action::Login).changeRequired && f.posts.size() == 2);
    f.req.newPassword = "changed";
    CHECK(f.run(Action::ChangePassword).passwordChanged);
    f.signIn = {200, "true"};
    CHECK(f.run(Action::Login).authenticated);
    f.online = false;
    f.now += 30;
    CHECK(!f.run(Action::Tick).connected && f.posts.size() == 4);
    f.connect = {400, R"({"detail":"User must have a hire"})"};
    CHECK(f.run(Action::Connect).hireRequired && f.posts.size() == 5);
}
void testHire() {
    CHECK(readHire({401, ""}) == HireState::Login);
    CHECK(readHire({204, ""}) == HireState::Form);
    CHECK(readHire({204, ""}, true) == HireState::Rejected);
    CHECK(readHire({200, R"({"status":0})"}) == HireState::Pending);
    CHECK(readHire({200, R"({"status":1})"}) == HireState::Accepted);
    CHECK(readHire({400, R"({"detail":"User must have a hire"})"}) == HireState::Expired);
    CHECK(readHire({200, "<html>"}) == HireState::Unknown);
    CHECK(hireRequest("2026-02-29T00:00:00Z", "2026-03-01T00:00:00Z").empty());
    CHECK(hireRequest("2026-03-01T00:00:00Z", "2026-02-01T00:00:00Z").empty());
    CHECK(hireRequest("2026-03-01T00:00:+1Z", "2026-04-01T00:00:00Z").empty());
    CHECK(!hireRequest("2028-02-29T00:00:00Z", "2028-03-01T00:00:00Z").empty());
}
void testSleepDisconnect() {
    using Stop = Core::SleepStop;
    auto init = [](Fixture& f) {
        f.req.disconnectOnSleep = true;
        f.req.options.autoConnect = f.req.options.autoReconnect = f.req.options.afterServer = false;
        CHECK(f.run(Action::Tick).connected);
    };
    auto suspend = [](Fixture& f, bool loseResponse = false) {
        const auto expected = f.core.countdown().sessionId;
        return f.core.disconnectForSleep(expected, f.req.localIp, [&](const auto& m, const auto& p, const auto& b) {
            auto response = f.serve(m, p, b);
            return loseResponse && m == "POST" ? Response{} : response;
        });
    };
    for (bool lost : {false, true}) {
        Fixture f;
        init(f);
        CHECK(suspend(f, lost) == (lost ? Stop::Unconfirmed : Stop::Accepted));
        CHECK(!f.online && f.auth && f.posts.size() == 1 && f.posts[0].starts_with("Internet/Login/Logout?"));
        f.core.networkLost();
        f.unavailable = true;
        CHECK(!f.run(Action::Tick).reachable && f.posts.size() == 1);
        f.unavailable = false;
        f.now += 60;
        auto s = f.run(Action::Tick);
        CHECK(s.connected && s.quotaRead && s.wakeLoginAccepted && s.debug.find("connect=wake") != std::string::npos);
        CHECK(f.posts.size() == 2 && f.posts.back() == "Internet/Login");
        f.core.networkLost();
        auto again = f.run(Action::Tick);
        CHECK(again.connected && !again.wakeLoginAccepted && f.posts.size() == 2);
    }
    for (int scenario = 0; scenario < 5; ++scenario) {
        Fixture f;
        init(f);
        if (scenario == 0) f.foreign = true;
        if (scenario == 1) ++f.session;
        if (scenario == 2) f.missing = true;
        if (scenario == 3) f.online = false;
        if (scenario == 4) f.req.localIp = "192.0.2.99";
        CHECK(suspend(f) == Stop::Skipped && f.posts.empty());
    }
    for (int scenario = 0; scenario < 6; ++scenario) {
        Fixture f;
        init(f);
        CHECK(suspend(f) == Stop::Accepted);
        f.core.networkLost();
        if (scenario == 0) f.foreign = f.online = true;
        if (scenario == 1) f.online = true;
        if (scenario == 2) f.mb = f.limit;
        if (scenario == 3) f.req.paused = true;
        if (scenario == 4) f.req.disconnectOnSleep = false;
        if (scenario == 5) f.usageTimeout = true;
        f.run(Action::Tick);
        CHECK(f.posts.size() == 1);
    }
    for (int reason : {2, 3}) {
        Fixture denied;
        init(denied);
        auto result = denied.core.disconnectForSleep(denied.session, denied.req.localIp,
            [&](const auto& m, const auto& p, const auto& b) {
                if (m == "POST")
                    return Response{};
                return denied.serve(m, p, b);
            });
        CHECK(result == Stop::Unconfirmed && denied.online);
        denied.stopReason = reason;
        denied.online = false;
        denied.core.networkLost();
        CHECK(denied.run(Action::Tick).quotaBlocked && denied.posts.empty());
    }
    // A new DHCP lease must not create a second session while the original is active.
    {
        Fixture moved;
        init(moved);
        moved.core.networkLost(true);
        auto request = moved.req;
        request.localIp = "192.0.2.99";
        request.options.autoReconnect = true;
        moved.online = false;
        moved.stopReason = 0;
        for (int i = 0; i < 2; ++i) {
            moved.now += 60;
            auto result = moved.core.run(request, [&](const auto& m, const auto& p, const auto& b) {
                return moved.serve(m, p, b);
            });
            CHECK(result.error && result.message == "Previous session still active" && moved.posts.empty());
        }
    }
    // The adapter may have been powered down before the app could send a logout.
    for (int reason : {2, 3, 4, 5}) {
        Fixture asleep;
        init(asleep);
        asleep.now += 7200;
        asleep.online = false;
        asleep.stopReason = reason;
        asleep.core.networkLost(true);
        auto s = asleep.run(Action::Tick);
        CHECK(s.connected == (reason == 5));
        CHECK(asleep.posts.size() == (reason == 5 ? 1u : 0u));
    }
    for (bool same : {true, false}) {
        Fixture interrupted;
        init(interrupted);
        interrupted.unavailable = true;
        interrupted.now += 60;
        CHECK(!interrupted.run(Action::Tick).ownerKnown);
        interrupted.core.networkLost(true, interrupted.session + (same ? 0 : 1));
        interrupted.now += 7200;
        interrupted.unavailable = interrupted.online = false;
        interrupted.stopReason = 5;
        CHECK(interrupted.run(Action::Tick).connected == same);
        CHECK(interrupted.posts.size() == (same ? 1u : 0u));
    }
    Fixture rejected;
    init(rejected);
    rejected.rejectDisconnect = true;
    CHECK(suspend(rejected) == Stop::Rejected);
    rejected.core.networkLost();
    CHECK(rejected.run(Action::Tick).connected && rejected.posts.size() == 1);
    Fixture idle;
    idle.online = false;
    idle.req.disconnectOnSleep = true;
    CHECK(!idle.run(Action::Tick).connected && suspend(idle) == Stop::Skipped);
    idle.core.networkLost();
    CHECK(!idle.run(Action::Tick).connected && idle.posts.empty());
}
void testBackgroundUsage() {
    Fixture f;
    auto verified = f.run(Action::Tick);
    const Transport transport = [&](const auto& method, const auto& path, const auto& body) {
        return f.serve(method, path, body);
    };
    UsageReport cache;
    cache.merge(fetchUsage(verified, transport));
    CHECK(cache.loaded && !cache.failed && cache.carriers.size() == 1);
    auto stamp = cache.carriers.front().dailyAsOf;
    CHECK(!stamp.empty() && cache.carriers.front().days.size() == 1);
    f.daily = {0, {}, true};
    cache.merge(fetchUsage(verified, transport));
    CHECK(cache.timedOut && cache.failed && cache.carriers.front().dailyStale);
    CHECK(cache.carriers.front().days.front().mb == 2.5 && cache.carriers.front().dailyAsOf == stamp);
    f.daily = {200, "invalid"};
    cache.merge(fetchUsage(verified, transport));
    CHECK(cache.failed && cache.carriers.front().dailyStale && cache.carriers.front().days.size() == 1);
    cache.merge(fetchUsage(verified, [](auto&, auto&, auto&) { return Response{}; }));
    CHECK(cache.failed && cache.carriers.front().dailyStale && cache.carriers.front().days.size() == 1);
    f.daily = {200, R"({"carrierUsage":{"310001":[{"date":"2026-12-21","megabyteUsage":4}]}})"};
    cache.merge(fetchUsage(verified, transport));
    CHECK(!cache.failed && !cache.carriers.front().dailyStale && cache.carriers.front().days.front().mb == 4);
    f.daily = {200, R"({"carrierUsage":{"310001":[]}})"};
    cache.merge(fetchUsage(verified, transport));
    CHECK(!cache.failed && cache.carriers.front().days.empty());
    f.daily = {401, {}};
    cache.merge(fetchUsage(verified, transport));
    CHECK(!cache.loaded && cache.carriers.empty());
    verified.email = "other@example.invalid";
    CHECK(fetchUsage(verified, transport).invalidAccount);
    CHECK(f.posts.empty() && f.quotaRequests == 1 && f.unexpected.empty());
}
void testQuotaTimeout() {
    Fixture f;
    CHECK(f.run(Action::Usage).usageLoaded);
    CHECK(!f.run(Action::Wallet).transactions.empty());
    f.usageTimeout = true;
    f.usageDelay = 11;
    f.seconds = 180;
    f.now += 15;
    const auto s = f.run(Action::Tick);
    CHECK(s.error && s.reachable && s.authenticated && s.connected && s.ownerKnown && s.devicesKnown);
    CHECK(s.sessionId == f.session && s.remaining == 169 && s.carrierId == f.current && s.nextRenew == -1);
    CHECK(!s.quotaKnown && !s.quotaRead && !s.quotaBlocked && s.used < 0 && s.limit < 0 && s.balance < 0);
    CHECK(s.resetSeconds < 0 && s.period.empty() && !s.usageLoaded && s.carriers.empty() && s.transactions.empty());
    CHECK(s.debug.find("quotaCheck=usage_timeout") != std::string::npos && f.posts.empty());
    f.now += 4;
    CHECK(!f.core.due() && !f.run(Action::Tick).changed);
    ++f.now;
    CHECK(f.core.due() && !f.run(Action::Tick).quotaKnown && f.posts.empty());
    f.now += 15;
    f.usageTimeout = false;
    auto restored = f.run(Action::Tick);
    CHECK(restored.quotaRead && restored.quotaKnown && restored.connected && f.posts.size() == 1 &&
          f.posts.front() == "Internet/Login/Renew");

    CHECK(restored.remaining == f.seconds && !f.core.due()); // Rechecked just before Renew.
    Fixture slow;
    slow.usageDelay = 11;
    auto delayed = slow.run(Action::Tick);
    CHECK(delayed.remaining == slow.seconds - 11 && delayed.nextRenew == slow.seconds - 311);
    CHECK(delayed.remaining == slow.core.countdown().remaining);
    Fixture pending;
    pending.started = "2026-12-22T02:03:00Z";
    pending.seconds = 180;
    CHECK(pending.run(Action::Tick).connected && pending.posts.size() == 1);
    pending.now += 5;
    pending.seconds -= 5;
    pending.activeDelay = 4;
    auto check = pending.run(Action::Tick);
    CHECK(check.lastRenew.empty() && check.remaining == 171 && pending.posts.size() == 1);
    CHECK(check.debug.find("renew=checking") != std::string::npos);
    for (int status : {0, 401, 500}) {
        Fixture error;
        CHECK(error.run(Action::Tick).connected);
        error.usageStatus = status;
        const auto failed = error.run(Action::Refresh);
        CHECK(failed.error && !failed.ownerKnown && !failed.quotaKnown && error.posts.empty());
        CHECK(status == 401 ? !failed.authenticated : !failed.reachable);
    }

    Fixture lost;
    CHECK(lost.run(Action::Tick).connected);
    lost.usageTimeout = true;
    CHECK(lost.run(Action::Refresh).connected);
    lost.online = lost.usageTimeout = false;
    lost.stopReason = 5;
    lost.now += 5;
    const auto offline = lost.run(Action::Tick);
    CHECK(offline.debug.find("stopReason=5 outage=0") != std::string::npos && lost.posts.empty());

    Fixture blocked;
    blocked.usageTimeout = true;
    blocked.mb = blocked.limit;
    CHECK(blocked.run(Action::Tick).connected && blocked.posts.empty());
    blocked.usageTimeout = false;
    blocked.now += 5;
    CHECK(!blocked.run(Action::Tick).connected && blocked.posts.size() == 1);

    Fixture manual;
    manual.online = false;
    manual.usageTimeout = true;
    CHECK(manual.run(Action::Connect).error && manual.posts.empty());
    manual.online = true;
    CHECK(manual.run(Action::Renew).error && manual.posts.empty());
    manual.unavailable = true;
    auto down = manual.run(Action::Refresh);
    CHECK(!down.reachable && !down.ownerKnown && !down.quotaKnown);
}
void testProtection() {
    Fixture f;
    f.foreignAfterQuota = true;
    f.mb = 1536;
    CHECK(f.run(Action::Tick).error && f.posts.empty());
    Fixture g;
    g.online = false;
    g.foreignAfterQuota = true;
    CHECK(g.run(Action::Connect).error && g.posts.empty());
    Fixture h;
    h.online = false;
    h.limitUnknown = true;
    CHECK(h.run(Action::Connect).error && h.posts.empty());
    h.limitUnknown = false;
    h.maxDevices = -1;
    CHECK(h.run(Action::Connect).connected && h.posts.size() == 1);
    h.walletDenied = true;
    auto result = h.run(Action::Wallet);
    CHECK(result.error && result.connected && result.ownerKnown && result.quotaKnown);
}
void testLiveNoQuota() {
    // Status 2 with a healthy gateway and 48,862 MB left on the same carrier.
    auto stop = [](Fixture& f) {
        f.limit = 102400;
        f.mb = 53537.71;
        f.current = 210295;
        f.maxDevices = 5;
        f.seconds = 2156;
        CHECK(f.run(Action::Tick).connected);
        f.online = false;
        f.stopReason = 2;
        f.now += 15;
        auto stopped = f.run(Action::Tick);
        CHECK(!stopped.connected && !stopped.quotaBlocked && !stopped.quotaKnown &&
              stopped.debug.find("stopReason=2 outage=0") != std::string::npos &&
              stopped.debug.find("checkInSec=5") != std::string::npos && f.posts.empty());
    };
    auto first = [](Fixture& f) {
        f.now += 5;
        f.serverNow = "2026-12-22T03:00:05Z";
        CHECK(f.core.due() && f.run(Action::Tick).debug.find("checkInSec=10") != std::string::npos);
        CHECK(f.posts.empty());
    };
    Fixture live;
    stop(live);
    first(live);
    live.now += 9;
    CHECK(!live.core.due() && !live.run(Action::Connect).connected && live.posts.empty());
    ++live.now;
    live.serverNow = "2026-12-22T03:00:15Z";
    auto result = live.run(Action::Tick);
    CHECK(result.connected && result.debug.find("connect=verified_quota") != std::string::npos);
    CHECK(live.posts.size() == 1 && live.posts.front() == "Internet/Login");
    live.online = false;
    live.now += 299;
    live.usageDelay = 2; // Crossing the deadline while reading must not bypass the cooldown.
    CHECK(live.run(Action::Tick).debug.find("quotaConflict=cooldown") != std::string::npos);
    live.usageDelay = 0;
    live.now += 297;
    CHECK(!live.core.due() && live.posts.size() == 1);
    ++live.now;
    live.serverNow = "2026-12-22T03:10:14Z";
    CHECK(live.core.due() && !live.run(Action::Tick).connected && live.posts.size() == 1);
    live.now += 5;
    live.serverNow = "2026-12-22T03:10:19Z";
    CHECK(!live.run(Action::Tick).connected && live.posts.size() == 1);
    live.now += 10;
    live.serverNow = "2026-12-22T03:10:29Z";
    CHECK(live.run(Action::Tick).connected && live.posts.size() == 2);

    for (int i = 0; i < 12; ++i) {
        Fixture f;
        stop(f);
        first(f);
        f.now += 10;
        if (i != 0) f.serverNow = "2026-12-22T03:00:15Z";
        if (i == 1) f.mb = f.limit;
        if (i == 2) f.req.options.reserveMB = 49000;
        if (i == 3) f.req.options.autoReconnect = false;
        if (i == 4) f.req.paused = true;
        if (i == 5) f.usageTimeout = true;
        if (i == 6) ++f.current;
        if (i == 7) f.foreignAfterQuota = true;
        if (i == 8) f.limitUnknown = true;
        if (i == 9) f.periodStart = "2026-12-22T01:00:00Z";
        if (i == 10) f.core.networkLost();
        if (i == 11) f.switchId = true;
        f.run(Action::Tick);
        CHECK(f.posts.empty());
        f.now += 300;
        f.run(Action::Tick);
        CHECK(f.posts.empty());
    }
    Fixture rollback;
    stop(rollback);
    first(rollback);
    rollback.now += 9;
    rollback.serverNow = "2026-12-22T03:00:20Z";
    CHECK(!rollback.run(Action::Refresh).connected && !rollback.core.due());
    ++rollback.now;
    rollback.serverNow = "2026-12-22T03:00:15Z";
    CHECK(rollback.run(Action::Tick).quotaBlocked && rollback.posts.empty());

    Fixture protectedSession;
    protectedSession.mb = protectedSession.limit;
    protectedSession.rejectDisconnect = true;
    CHECK(protectedSession.run(Action::Tick).error && protectedSession.posts.size() == 1);
    protectedSession.now += 5;
    protectedSession.mb = 1;
    CHECK(protectedSession.run(Action::Refresh).connected);
    protectedSession.now += 15;
    protectedSession.online = false;
    protectedSession.stopReason = 2;
    CHECK(protectedSession.run(Action::Tick).quotaBlocked && protectedSession.posts.size() == 1);
}

void testRestartNoQuota() {
    auto interrupt = [](Fixture& f) {
        CHECK(f.run(Action::Tick).connected);
        f.core.networkLost();
        f.shipOffline = true;
        CHECK(!f.run(Action::Tick).reachable);
        f.shipOffline = f.online = false;
        f.stopReason = 2;
        f.now += 5;
    };
    auto confirm = [](Fixture& f) {
        f.now += 5;
        f.serverNow = "2026-12-22T03:00:05Z";
        return f.run(Action::Tick);
    };
    Fixture reboot;
    interrupt(reboot);
    reboot.auth = false;
    const auto pending = reboot.run(Action::Tick);
    CHECK(!pending.connected && !pending.quotaBlocked && !pending.quotaKnown &&
          pending.debug.find("quotaConflict=recheck") != std::string::npos);
    CHECK(reboot.posts.size() == 1 && reboot.posts[0] == "Authentication/Login");
    reboot.now += 2;
    CHECK(!reboot.run(Action::Refresh).connected && !reboot.core.due());
    reboot.now += 3;
    CHECK(reboot.core.due());
    reboot.serverNow = "2026-12-22T03:00:05Z";
    CHECK(!reboot.run(Action::Tick).connected && reboot.posts.size() == 1);
    reboot.now += 10;
    reboot.serverNow = "2026-12-22T03:00:15Z";
    CHECK(reboot.run(Action::Tick).connected && reboot.posts.size() == 2 && reboot.posts.back() == "Internet/Login");
    reboot.now += 15;
    CHECK(reboot.run(Action::Tick).connected && reboot.posts.size() == 2);

    for (int scenario = 0; scenario < 12; ++scenario) {
        Fixture f;
        interrupt(f);
        if (scenario == 0) f.stopReason = 3;
        if (scenario == 1) f.mb = f.limit;
        if (scenario == 2) f.req.options.autoReconnect = false;
        if (scenario == 3) f.req.options.reserveMB = 1530;
        CHECK(!f.run(Action::Tick).connected && f.posts.empty());
        if (scenario == 4) f.req.paused = true;
        if (scenario == 5) ++f.current;
        if (scenario == 6) f.req.options.autoReconnect = false;
        if (scenario == 7) f.mb = f.limit;
        if (scenario == 8) f.usageTimeout = true;
        if (scenario == 9) f.foreign = f.online = true;
        if (scenario == 10) f.limitUnknown = true;
        if (scenario == 11) f.core.networkLost();
        CHECK(!confirm(f).connected && f.posts.empty());
    }
    for (bool wake : {false, true}) {
        Fixture invalid;
        interrupt(invalid);
        if (wake)
            invalid.core.networkLost();
        else
            invalid.now += 361;
        CHECK(invalid.run(Action::Tick).quotaBlocked && invalid.posts.empty());
    }
    Fixture delayed;
    interrupt(delayed);
    CHECK(!delayed.run(Action::Tick).connected);
    delayed.usageDelay = 61;
    CHECK(confirm(delayed).quotaBlocked && delayed.posts.empty());

    Fixture stale;
    interrupt(stale);
    CHECK(!stale.run(Action::Tick).connected);
    stale.now += 5;
    CHECK(stale.run(Action::Tick).quotaBlocked && stale.posts.empty());
    Fixture rejected;
    interrupt(rejected);
    rejected.connect = {400, R"({"detail":"MB quota exceeded"})"};
    CHECK(!rejected.run(Action::Tick).connected);
    CHECK(!confirm(rejected).connected && rejected.posts.empty());
    rejected.now += 10;
    rejected.serverNow = "2026-12-22T03:00:15Z";
    CHECK(rejected.run(Action::Tick).quotaBlocked && rejected.posts.size() == 1);
    rejected.now += 299;
    CHECK(!rejected.core.due() && !rejected.run(Action::Refresh).connected && rejected.posts.size() == 1);
    ++rejected.now;
    rejected.serverNow = "2026-12-22T03:05:15Z";
    CHECK(rejected.core.due() && !rejected.run(Action::Tick).connected && rejected.posts.size() == 1);
    rejected.connect = {200, "true"};
    rejected.now += 5;
    rejected.serverNow = "2026-12-22T03:05:20Z";
    CHECK(!rejected.run(Action::Tick).connected && rejected.posts.size() == 1);
    rejected.now += 10;
    rejected.serverNow = "2026-12-22T03:05:30Z";
    CHECK(rejected.run(Action::Tick).connected && rejected.posts.size() == 2);
}
void testWakeRecovery() {
    for (bool reconnect : {false, true}) {
        for (bool expiredLogin : {false, true}) {
            Fixture f;
            f.req.options.autoConnect = true;
            f.req.options.autoReconnect = reconnect;
            f.seconds = 1329;
            CHECK(f.run(Action::Tick).connected);
            f.now += 3675;
            f.core.networkLost(); // Wake with working Wi-Fi and the same IP.
            f.online = false;
            f.auth = !expiredLogin;
            f.stopReason = 5;
            f.seconds = 14400;
            const auto s = f.run(Action::Tick);
            CHECK(s.debug.find("stopReason=5 outage=1") != std::string::npos);
            CHECK(s.connected == reconnect && s.quotaKnown);
            CHECK(f.posts.size() == size_t(expiredLogin) + size_t(reconnect));
            if (reconnect)
                CHECK(f.posts.back() == "Internet/Login" && s.nextRenew == 14100);
            f.core.networkLost();
            CHECK(f.run(Action::Tick).connected == reconnect);
            CHECK(f.posts.size() == size_t(expiredLogin) + size_t(reconnect));
        }
    }
    for (int reason : {2, 3, 4, 5}) {
        Fixture f;
        f.req.options.autoConnect = true;
        CHECK(f.run(Action::Tick).connected);
        f.core.networkLost();
        f.online = false;
        f.stopReason = reason;
        f.req.paused = reason == 5;
        CHECK(!f.run(Action::Tick).connected && f.posts.empty());
    }
    Fixture low;
    CHECK(low.run(Action::Tick).connected);
    low.core.networkLost();
    low.online = false;
    low.stopReason = 5;
    low.mb = low.limit;
    CHECK(low.run(Action::Tick).quotaBlocked && low.posts.empty());
}
void testRecovery() {
    Fixture settings;
    CHECK(settings.run(Action::Tick).connected);
    settings.online = false;
    settings.stopReason = 5;
    settings.core.refreshSoon();
    CHECK(!settings.run(Action::Tick).connected && settings.posts.empty());
    Fixture f;
    f.unavailable = true;
    for (int delay : {5, 15, 30, 60, 120, 300, 300}) {
        const int before = f.shipRequests;
        CHECK(!f.run(Action::Tick).reachable && f.shipRequests == before + 1);
        f.now += delay - 1;
        CHECK(!f.run(Action::Tick).changed && f.shipRequests == before + 1);
        ++f.now;
    }
    f.unavailable = false;
    CHECK(f.run(Action::Tick).connected);
    f.core.networkLost();
    f.online = false;
    f.stopReason = 5;
    CHECK(f.run(Action::Tick).connected && f.posts.size() == 1);
    f.online = false;
    f.stopReason = 4;
    f.now += 90;
    CHECK(!f.run(Action::Tick).connected && f.posts.size() == 1);
    f.req.options.afterServer = true;
    CHECK(f.run(Action::Connect).connected);
    f.online = false;
    f.now += 90;
    CHECK(f.run(Action::Tick).connected && f.posts.size() == 3);
}
void testResumeAfterManualDisconnect() {
    Fixture f;
    f.req.options.autoConnect = true;
    f.req.options.afterServer = true;
    CHECK(f.run(Action::Tick).connected);
    f.req.deviceId = f.session;
    CHECK(f.run(Action::Disconnect).paused && !f.online);
    f.req.pausedSession = f.session;
    f.req.deviceId = 0;
    f.now += 60;
    CHECK(f.run(Action::Tick).paused && f.posts.size() == 1);
    f.limitUnknown = true;
    CHECK(f.run(Action::Connect).paused && f.posts.size() == 1);
    f.limitUnknown = false;
    f.online = true; // Delayed server data still shows the old session.
    f.now += 60;
    CHECK(f.run(Action::Tick).paused);
    ++f.session;
    f.foreign = true;
    f.now += 60;
    CHECK(f.run(Action::Tick).paused);
    f.foreign = false;
    f.missing = true;
    f.now += 60;
    CHECK(f.run(Action::Tick).paused);
    f.missing = false; // Browser connected the same account on this PC.
    f.now += 60;
    auto s = f.run(Action::Tick);
    CHECK(!s.paused && s.connected && s.nextRenew == 3250 && f.posts.size() == 1);
    f.online = false;
    f.now += 60;
    CHECK(f.run(Action::Tick).connected && f.posts.size() == 2);

    Fixture manual;
    manual.req.options.autoConnect = false;
    manual.req.options.keepAlive = true;
    manual.req.paused = true;
    manual.req.pausedSession = manual.session - 1;
    auto active = manual.run(Action::Tick);
    CHECK(!active.paused && active.nextRenew == 3250 && manual.posts.empty());
    manual.now += 3250;
    manual.seconds = 300;
    manual.run(Action::Tick);
    CHECK(manual.posts.size() == 1 && manual.posts.front() == "Internet/Login/Renew");
}
void testRenewWhileConnectionPaused() {
    Fixture f;
    f.req.paused = true;
    f.req.pausedSession = f.session;
    f.req.options.autoConnect = true;
    f.req.options.keepAlive = true;
    auto s = f.run(Action::Tick);
    CHECK(s.connected && s.paused && s.nextRenew == 3250 && f.posts.empty());
    f.now += 3250;
    f.seconds = 300;
    s = f.run(Action::Tick);
    CHECK(s.paused && f.posts.size() == 1 && f.posts.front() == "Internet/Login/Renew");
    f.now += 5;
    f.seconds = 3595;
    s = f.run(Action::Tick);
    CHECK(s.paused && !s.lastRenew.empty() && s.nextRenew == 3295);
    f.online = false;
    f.now += 60;
    s = f.run(Action::Tick);
    CHECK(s.paused && !s.connected && f.posts.size() == 1);

    Fixture off;
    off.req.paused = true;
    off.req.pausedSession = off.session;
    off.req.options.keepAlive = false;
    off.seconds = 1;
    CHECK(off.run(Action::Tick).nextRenew == -1 && off.req.paused && off.posts.empty());

    Fixture empty;
    empty.req.paused = true;
    empty.req.pausedSession = empty.session;
    empty.req.options.keepAlive = true;
    empty.req.options.protectWallet = false;
    empty.seconds = 1;
    empty.mb = 1536;
    CHECK(empty.run(Action::Tick).quotaBlocked && empty.req.paused && empty.posts.empty());
}
void testImmediateRenewalAfterConnect() {
    Fixture f;
    f.online = false;
    f.seconds = 1;
    CHECK(f.run(Action::Connect).nextRenew == 0 && f.core.due());
    f.run(Action::Tick);
    CHECK(f.posts.size() == 2 && f.posts.back() == "Internet/Login/Renew");
    CHECK(!f.core.due());
}
void testRenewRetryLimit() {
    Fixture f;
    f.run(Action::Refresh);
    f.seconds = 250;
    for (int attempt = 0; attempt < 6; ++attempt) {
        f.now += 15;
        f.seconds -= 15;
        const auto s = f.run(Action::Tick);
        CHECK(s.debug.find(attempt < 4 ? "renew=sent" : "renew=retry_limit") != std::string::npos);
    }
    CHECK(f.posts.size() == 4);
    Fixture manual;
    manual.req.options.keepAlive = false;
    manual.seconds = 0;
    CHECK(manual.run(Action::Renew).error && manual.posts.empty());
}
} // namespace
int main(int argc, char** argv) {
    try {
        if (argc == 2 && std::string_view(argv[1]) == "--stress") {
            Fixture f;
            const auto carrier = f.current;
            for (int i = 0; i < 100000; ++i) {
                f.current = carrier + (i % 4 == 1);
                f.now += 15;
                auto s = f.run(i % 20 ? Action::Tick : Action::Usage);
                CHECK(s.quotaKnown && s.carrierId == f.current && s.nextRenew > 0 && f.posts.empty());
            }
            return 0;
        }
        testOwnership();
        testSession();
        testQuota();
        testMeasurementSources();
        testQuotaPolling();
        testDebugTrace();
        testAuth();
        testHire();
        testBackgroundUsage();
        testQuotaTimeout();
        testProtection();
        testLiveNoQuota();
        testRestartNoQuota();
        testSleepDisconnect();
        testWakeRecovery();
        testRecovery();
        testResumeAfterManualDisconnect();
        testRenewWhileConnectionPaused();
        testImmediateRenewalAfterConnect();
        testRenewRetryLimit();
        testExpectedSession();
        testStartupOptions();
        testLoginGuards();
        testExpiryAndCountdown();
        std::cout << "Offline core tests passed\n";
        return 0;
    } catch (const std::exception& e) {
        std::cerr << e.what() << '\n';
        return 1;
    }
}
