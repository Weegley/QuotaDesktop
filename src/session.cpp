#include "ui.h"
#include <cstdio>
#include <thread>
namespace quota {
std::optional<ULONGLONG> sleepTimeMs() {
    ULONGLONG awake = 0;
    const auto uptime = GetTickCount64();
    if (!QueryUnbiasedInterruptTime(&awake) || GetTickCount64() - uptime > 100)
        return std::nullopt;
    // Before the first sleep the higher-resolution clock may be slightly ahead of GetTickCount64.
    return uptime - (std::min)(uptime, awake / 10000);
}

bool Session::wakePending(std::optional<ULONGLONG> current) {
    // Clock bias covers a missed power notification. A slow request or a
    // wall-clock adjustment alone must never authorize reconnecting.
    if (current && sleepMs && *current > *sleepMs + 1000)
        wake = true;
    return wake.load();
}

bool Session::consumeWake(std::optional<ULONGLONG> current) {
    wakePending(current);
    if (current)
        sleepMs = current;
    if (!wake.exchange(false))
        return false;
    core.networkLost(true, beforeSleep.exchange(0));
    return true;
}

Session::Notice Session::connectionNotice(const Snapshot& old, const Snapshot& current) {
    if (!current.changed)
        return Notice::None;
    if (current.acceptedStop)
        pendingStop = current.acceptedStop;
    if (current.paused || current.loggedOut || current.foreign)
        wakeLoginPending = false;
    if (wakeLoginPending && current.connected && current.ownerKnown) {
        wakeLoginPending = false;
        pendingLoss = pendingStop = 0;
        return Notice::WakeRestored;
    }
    // Dualog can acknowledge Logout before the active list reflects it.
    if (pendingStop && current.ownerKnown) {
        if (!current.connected) {
            pendingLoss = pendingStop = 0;
            return Notice::None;
        }
        if (current.sessionId != pendingStop)
            pendingStop = 0;
    }
    const bool wasConnected = old.connected && old.ownerKnown;
    if (pendingLoss) {
        const auto prior = pendingLoss;
        pendingLoss = 0;
        if (current.ownerKnown && current.connected)
            return current.sessionId == prior ? Notice::None : Notice::Restored;
        return Notice::Lost;
    }
    if (!wasConnected && current.connected && current.ownerKnown)
        return old.sessionId ? Notice::Restored : Notice::Connected;
    if (wasConnected && !current.ownerKnown && current.error && !current.loggedOut && old.sessionId) {
        pendingLoss = old.sessionId;
        return Notice::Pending;
    }
    if (wasConnected && (!current.connected || !current.ownerKnown))
        return Notice::Lost;
    return Notice::None;
}

std::string logTimestamp() {
    SYSTEMTIME t{};
    GetLocalTime(&t);
    char stamp[40];
    std::snprintf(stamp, sizeof(stamp), "%04d-%02d-%02d %02d:%02d:%02d.%03d", t.wYear, t.wMonth,
                  t.wDay, t.wHour, t.wMinute, t.wSecond, t.wMilliseconds);
    return stamp;
}
void DebugLog::add(std::string text, int level) {
    auto stamp = logTimestamp() + (level == 0 ? "   INFO   " : "   DEBUG   ");
    std::lock_guard lock(mutex);
    if (lines.size() >= 2048)
        lines.pop_front();
    lines.emplace_back(level, stamp + text);
}
Response DebugLog::request(Client& client, const std::string& method, const std::string& path,
                           const std::string& body, const std::function<bool()>& cancelled) {
    // Only internal endpoint names. Strip queries, device addresses and session IDs.
    auto route = path.substr(0, path.find('?'));
    if (route.starts_with("/api/v1/"))
        route.erase(0, 8);
    if (auto id = route.find_first_of("0123456789"); id != std::string::npos)
        route.replace(id, std::string::npos, "{id}");
    auto label = method + " " + route;
    add(label + " start");
    const auto start = Clock::now();
    auto reply = client.request(method, path, body, cancelled, [&](const std::string& diagnostic) {
        add(label + " " + diagnostic);
    });
    const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - start).count();
    add(label + " HTTP=" + std::to_string(reply.status) + " ms=" + std::to_string(ms) +
        (reply.status ? "" : " error=" + client.error()));
    return reply;
}
namespace {
const char* actionName(Action action) {
    static constexpr const char* names[] = {"Tick", "Refresh", "Probe", "Login", "Logout", "Connect",
                                             "Disconnect", "Renew", "DisconnectDevice", "ChangePassword",
                                             "Usage", "Wallet"};
    static_assert(std::size(names) == static_cast<size_t>(Action::Wallet) + 1);
    return names[static_cast<size_t>(action)];
}
std::string networkMessage(const std::string& error, bool russian) {
    if (russian) {
        if (error == "Cannot verify the current Wi-Fi SSID")
            return "Windows не сообщила имя текущей сети Wi-Fi";
        if (error == "Connected to a different Wi-Fi network")
            return "Текущая сеть Wi-Fi не совпадает с выбранной в профиле";
        if (error == "Selected network adapter unavailable")
            return "Выбранный сетевой адаптер недоступен";
        if (error == "No matching route to server on selected network")
            return "В выбранной сети нет маршрута к серверу";
        if (error == "Cannot resolve server address")
            return "Не удалось определить адрес сервера";
    }
    return error;
}
struct NetworkView {
    std::vector<Adapter> nets;
    std::string key;
};
NetworkView currentNetwork(const Preferences& prefs) {
    bool needNames = std::any_of(prefs.profiles.begin(), prefs.profiles.end(),
                                 [](const Profile& p) { return !p.ssid.empty() && !p.trusted.empty(); });
    NetworkView view;
    view.nets = adapters(needNames ? AdapterQuery::PhysicalWithSsid : AdapterQuery::Physical);
    std::sort(view.nets.begin(), view.nets.end(), [](const Adapter& a, const Adapter& b) { return a.id < b.id; });
    for (const auto& net : view.nets) {
        if (!net.ip.empty())
            view.key += net.id + "|" + net.ip + "|" + net.ssid + "\n";
    }
    return view;
}
int switchCandidate(const Preferences& prefs, std::vector<Adapter> nets, bool lanFailed, bool signedIn) {
    int candidate = matchNetwork(prefs, nets, signedIn);
    if (candidate != prefs.active || !lanFailed)
        return candidate;
    const auto& f = prefs.profiles.at(prefs.active);
    auto wired = std::find_if(nets.begin(), nets.end(), [&](const Adapter& net) {
        return net.ethernet && (net.id == f.adapter || (f.adapter.empty() && f.network.starts_with(net.id + "|")));
    });
    if (wired == nets.end())
        return candidate;
    std::erase_if(nets, [](const Adapter& net) { return !net.wifi; });
    return matchNetwork(prefs, nets, signedIn);
}
} // namespace
void Frame::save() {
    if (demo || closing)
        return;
    try {
        saveSettings(prefs, configPath());
    } catch (...) {
        record(3, T("Could not save settings", "Не удалось сохранить настройки"));
    }
}
void Frame::cancelSession() {
    forgetComputerNames();
    cancelHistory(true);
    usagePending = false;
    selectedCarrier = 0;
    if (session)
        session->cancelled = true;
    session.reset();
}
void Frame::bindProfileFields() {
    dirty = profile().draft.active;
    probeInfo.clear();
    profiles->Clear();
    for (auto& f : prefs.profiles)
        profiles->Append(W(f.name));
    profiles->SetSelection(prefs.active);
}
void Frame::loadProfile(bool manual) {
    nextMeter = nextApps = {};
    meterStatus.clear();
    meterError = 0;
    meterWaiting = false;
    meterMismatchUntil = {};
    checkingProfile = -1;
    startupCheck = false;
    manualProfile = manual;
    if (manual && !demo && prefs.autoProfile && prefs.profiles.size() >= 2)
        networkKey = currentNetwork(prefs).key;
    nextProfileProbe = {};
    tick = {};
    auto& p = profile();
    // Subscribe to manual disconnect notifications before the first signal loss.
    if (!demo && p.keepWifi)
        (void)wifiPaused(p.adapter, p.ssid);
    cancelSession();
    state = {};
    ip.clear();
    trafficAdapter.clear();
    trafficInterrupted = true;
    trafficUpdate();
    remote.clear();
    updated.clear();
    secret.clear();
    nextSecret.clear();
    sampleCarrier = 0;
    bindProfileFields();
    const bool needsLogin = dirty || p.trusted.empty() || p.loginBlocked() || p.encrypted.empty() ||
                            !p.automation.autoLogin;
    if (needsLogin)
        prefs.compact = false;
    if (demo && !needsLogin && !p.username.empty())
        simulate(Action::Login, {}, true);
    // Only startup and automatic profile selection choose a landing page.
    if (!manual)
        book->ChangeSelection(needsLogin && !state.authenticated ? 3 : 0);
    renderLists();
    refreshView();
    position();
    save();
}
void Frame::testServer(bool login, bool connectAfterLogin) {
    if (!ready() || (login && state.authenticated))
        return;
    if (login && !demo) {
        const auto& f = profile();
        if (f.server.empty() || f.username.empty() || (f.encrypted.empty() && f.draft.protectedPassword.empty()) ||
            (f.draft.active && (f.draft.server != f.server || f.draft.username != f.username))) {
            if (!profileDialog(ProfileAction::Edit) || !ready() || state.authenticated)
                return;
        }
    }
    auto& p = profile();
    const auto server = p.server;
    if (!login) {
        if (server.empty())
            return;
        if (demo) {
            probeInfo = T("Demo server available", "Демо-сервер доступен");
            refreshView();
            return;
        }
        debugLog->add("Probe GET Ship start");
        pending = Action::Probe;
        probeInfo = T("Checking server…", "Проверка сервера…");
        job = std::async(std::launch::async, [server, adapter = p.adapter, lang = ru, log = debugLog,
                                              disableKeepAlive = p.disableKeepAlive] {
            Result out;
            const auto start = Clock::now();
            auto probe = probeServer(server, adapter, lang, disableKeepAlive, [&](const std::string& event) {
                log->add("Probe GET Ship " + event);
            });
            log->add("Probe GET Ship ms=" + std::to_string(
                std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - start).count()) +
                " reachable=" + std::to_string(probe.result.reachable));
            out.snap = std::move(probe.result);
            out.ip = probe.local;
            out.remote = probe.remote;
            return out;
        });
        refreshView();
        return;
    }
    secret.clear();
    if (!demo) {
        try {
            secret = unprotect(p.draft.active && !p.draft.protectedPassword.empty()
                                   ? p.draft.protectedPassword : p.encrypted);
        } catch (...) {
            tell(T("Re-enter the password in the profile editor", "Введите пароль заново в редакторе профиля"));
            return;
        }
    }
    if (server.empty() || ((p.username.empty() || secret.empty()) && !demo)) {
        secret.clear();
        tell(T("Enter server, login and password", "Укажите сервер, логин и пароль"));
        return;
    }
    checkingProfile = -1;
    startupCheck = false;
    dirty = !demo && p.draft.active;
    // Probing a known server with unchanged credentials must not persist a lockout.
    if (!demo && (dirty || p.trusted.empty() || p.encrypted.empty()))
        p.loggedOut = true;
    probeInfo.clear();
    cancelSession();
    state = {};
    ip.clear();
    trafficAdapter.clear();
    trafficInterrupted = true;
    trafficUpdate();
    renderLists();
    save();
    run(Action::Probe, {}, true, connectAfterLogin ? FollowUp::Connect : FollowUp::None);
}
void Frame::cancelHistory(bool forget) {
    if (historyStop) {
        historyStop->store(true);
        historyJob = {};
        historyStop.reset();
    }
    if (forget) {
        nextUsage = {};
        historyReport = {};
    } else if (historyReport.loaded)
        historyReport.merge({});
}

void Frame::startHistory() {
    if (!session || !state.authenticated || !state.trusted || historyJob.valid() || session->wake)
        return;
    nextUsage = Clock::now() + 60s;
    if (!historyReport.loaded && state.carrierId) {
        Carrier current;
        current.id = state.carrierId;
        current.name = state.provider;
        current.dailyStatus = DailyStatus::Unavailable;
        historyReport.carriers = {std::move(current)};
    }
    try {
        auto reader = session->http.historyReader();
        if (!reader)
            throw std::runtime_error("No verified session");
        Snapshot identity;
        identity.email = state.email;
        identity.authenticated = identity.trusted = true;
        identity.volumeEnabled = state.volumeEnabled;
        identity.carrierId = state.carrierId;
        historyStop = std::make_shared<std::atomic_bool>(false);
        debugLog->add("action=Usage start background=1");
        // A synchronous WinHTTP receive cannot be interrupted by closing its handle
        // on the UI thread. Only the worker owns the reader. Dropping the result
        // on profile change or exit must never join a blocked receive.
        std::packaged_task<UsageReport()> task([reader = std::move(reader), identity = std::move(identity),
                                                stop = historyStop, log = debugLog, bias = sleepTimeMs()] {
            const auto start = Clock::now();
            const auto cancelled = [&] {
                const auto current = sleepTimeMs();
                if (!reader->historyValid() || (current && bias && *current > *bias + 1000))
                    stop->store(true);
                return stop->load();
            };
            const auto expired = [&] { return cancelled() || Clock::now() - start >= 90s; };
            auto report = fetchUsage(identity, [&](const auto& method, const auto& path, const auto& body) {
                if (expired())
                    return Response{};
                return log->request(*reader, method, path, body, expired);
            });
            if (cancelled())
                return UsageReport{};
            log->add("action=Usage background=1 loaded=" + std::to_string(report.loaded) +
                     " dailyTimeout=" + std::to_string(report.timedOut) + " ms=" +
                     std::to_string(std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - start).count()));
            return report;
        });
        auto result = task.get_future();
        std::thread(std::move(task)).detach();
        historyJob = std::move(result);
    } catch (...) {
        historyStop.reset();
        historyReport.merge({});
        record(2, T("History unavailable", "История недоступна"));
    }
    renderUsage();
    refreshView();
}

void Frame::pollHistory() {
    if (!historyJob.valid() || historyJob.wait_for(0s) != std::future_status::ready)
        return;
    UsageReport report;
    try {
        report = historyJob.get();
    } catch (...) {
        report.failed = true;
    }
    if (session && !session->wake && state.authenticated && state.trusted && !logoutIntent) {
        if (historyStop->load())
            report = {};
        historyReport.merge(std::move(report));
        if (historyReport.failed) {
            nextUsage = Clock::now() + 60s;
            record(2, historyReport.timedOut ? T("Daily history timed out", "Истекло время ожидания истории по дням")
                                             : T("History unavailable or incomplete", "История недоступна или неполна"));
        }
    }
    historyStop.reset();
    renderUsage();
    refreshView();
}

bool Frame::usageDue(Clock::time_point now) const {
    return !prefs.compact && book->GetSelection() == 2 && !historyJob.valid() &&
           (usagePending || (!demo && now >= nextUsage));
}

bool Frame::dispatchUsage() {
    if (!usageDue(Clock::now()) || busy() || !state.authenticated || startupCheck ||
        (!demo && (!session || session->wake || !state.trusted || !IsShown() || IsIconized())) ||
        (usagePending && !IsEnabled()))
        return false;
    run(Action::Usage);
    return true;
}
void Frame::beginSleep() {
    if (sleepPending)
        return;
    sleepPending = true;
    // Also bound the cycle if there is no session or the profile opts out.
    suspendUntil = Clock::now() + 5s;
    // Timestamp now, defer disk and log-view work until the GUI can run again.
    debugLog->add(S(T("Entering sleep mode", "Переход в спящий режим")), 0);
    suspendInternet();
}

void Frame::resumeSleep(bool automatic) {
    const auto now = Clock::now();
    // The automatic wake can be followed by a user wake much later.
    const auto bias = sleepTimeMs();
    if (!sleepPending && resumeSeen &&
        (!automatic || !bias || !lastResumeBias || *bias <= *lastResumeBias + 1000))
        return;
    sleepPending = false;
    resumeSeen = true;
    lastResumeBias = bias;
    debugLog->add(S(T("Resumed from sleep", "Выход из спящего режима")), 0);
    suspendUntil = {};
    nextMeter = nextApps = {};
    if (!session)
        return;
    session->wake = true;
    cancelHistory(false);
    forgetComputerNames();
    state.remaining = state.nextRenew = -1;
    state.ownerKnown = state.quotaKnown = false;
    renderUsage();
    tick = scan = now;
    refreshView();
}

void Frame::suspendInternet() {
    if (!session || !prefs.disconnectOnSleep || !own() ||
        !state.connected || !state.sessionId || ip.empty() || dirty || profile().paused || profile().loginBlocked() ||
        logoutIntent || session->wake || session->cancelled)
        return;
    // Windows can suspend the process after roughly two seconds. Never join a
    // blocked worker or let a queued logout start after the machine wakes.
    if (!job.valid() || pending == Action::Tick)
        session->beforeSleep = state.sessionId;
    const auto deadline = Clock::now() + 1500ms;
    const auto bias = sleepTimeMs();
    try {
        if (job.valid()) {
            if (pending != Action::Tick || job.wait_for(250ms) != std::future_status::ready) {
                debugLog->add("suspend disconnect=skipped busy=1");
                return;
            }
            // The core owns the latest verified state. Do not present a pre-sleep
            // result or open a modal dialog from inside the power notification.
            auto completed = job.get();
            if (completed.source != session || !completed.snap.connected || completed.snap.sessionId != state.sessionId)
                return;
        }
        pending = Action::Tick;
        job = std::async(std::launch::async, [ctx = session, log = debugLog, expected = state.sessionId,
                                              local = ip, network = profile().network, deadline, bias, russian = ru] {
            auto expired = [&] {
                const auto current = sleepTimeMs();
                return ctx->cancelled || ctx->wake || Clock::now() >= deadline ||
                       (bias && current && *current > *bias + 100);
            };
            auto& http = ctx->http;
            if (!expired() && http.networkId() == network && http.localIp() == local) {
                auto result = ctx->core.disconnectForSleep(expected, local, [&](const auto& method, const auto& path,
                                                                               const auto& body) {
                    if (expired())
                        return Response{409, {}};
                    return log->request(http, method, path, body, expired);
                });
                if (result == Core::SleepStop::Accepted)
                    log->add(russian ? "Dualog принял запрос на отключение перед сном"
                                     : "Dualog accepted the disconnect request before sleep", 0);
                log->add(std::string("suspend disconnect=") +
                         (result == Core::SleepStop::Accepted      ? "accepted"
                          : result == Core::SleepStop::Unconfirmed ? "unconfirmed"
                          : result == Core::SleepStop::Rejected    ? "rejected"
                                                                   : "skipped"));
            } else
                log->add("suspend disconnect=skipped route_or_deadline=1");
            Result done;
            done.sleepWork = true;
            return done;
        });
        if (job.wait_until(deadline) != std::future_status::ready)
            debugLog->add("suspend disconnect=deadline");
    } catch (...) {
        debugLog->add("suspend disconnect=worker_error");
    }
}

void Frame::run(Action a, Device target, bool stop, FollowUp follow) {
    if ((a == Action::Tick ? busy() : !ready()))
        return;
    if (a == Action::Connect && !state.authenticated) {
        if (!state.foreign && !state.connected)
            testServer(true, true);
        return;
    }
    if (a == Action::Usage)
        usagePending = false;
    auto& f = profile();
    const bool connectAfterLogin = follow == FollowUp::Connect;
    std::optional<ProfileRemoval> removal;
    if (follow == FollowUp::DeleteProfile) {
        if (a != Action::Disconnect || !own() || !state.connected || !target.id ||
            target.id != state.sessionId || target.ip != ip)
            return;
        removal = ProfileRemoval{prefs.active, target};
    }
    if (demo) {
        simulate(a, target, stop, connectAfterLogin);
        if (removal && removal->confirmed(prefs.active, ip, state))
            eraseProfile();
        return;
    }
    if (a == Action::Usage) {
        startHistory();
        return;
    }
    if (!session)
        session = std::make_shared<Session>(f);
    Request r;
    r.action = a;
    r.requirePasswordCheck = a == Action::Login;
    r.connectAfterLogin = connectAfterLogin;
    r.disconnectOnSleep = prefs.disconnectOnSleep;
    r.russian = ru;
    r.options = Options{f.automation, f.flags, f.remember};
    if (dirty || f.draft.active)
        r.options.autoLogin = false;
    r.username = f.username;
    r.trustedShip = f.trusted;
    r.paused = f.paused;
    r.pausedSession = f.pausedSession;
    r.loggedOut = f.loginBlocked();
    r.deviceId = target.id;
    r.deviceIp = target.ip;
    r.disconnectOnLogout = stop;
    if (a == Action::Disconnect || a == Action::Renew) {
        if (!own() || !state.connected || !state.sessionId)
            return;
        r.deviceId = target.id ? target.id : state.sessionId;
    }
    if (a == Action::Login || a == Action::ChangePassword) {
        r.password = secret;
        r.newPassword = nextSecret;
    }
    if (a == Action::Disconnect || (a == Action::DisconnectDevice && target.ip == ip)) {
        f.paused = true;
        f.pausedSession = r.deviceId;
    }
    pending = a;
    debugLog->add(std::string("action=") + actionName(a) + " start bound=" + std::to_string(!f.adapter.empty()) +
                  " httpKeepAlive=" + std::to_string(!f.disableKeepAlive) +
                  " keepAlive=" + std::to_string(r.options.keepAlive) +
                  " autoConnect=" + std::to_string(r.options.autoConnect) +
                  " autoReconnect=" + std::to_string(r.options.autoReconnect) +
                  " paused=" + std::to_string(r.paused) +
                  " reserveMB=" + std::to_string(r.options.reserveMB));
    const bool measure = prefs.trafficLog && a != Action::Probe && a != Action::Logout;
    const bool readMacs = measure || (devices && devices->IsShownOnScreen() && !IsIconized());
    job = std::async(std::launch::async, [ctx = session, f, r = std::move(r), log = debugLog, measure, readMacs,
                                          knownAdapter = trafficAdapter, removal]() mutable {
        Result out;
        out.source = ctx;
        out.removal = removal;
        out.connectAfterLogin = r.connectAfterLogin;
        auto& http = ctx->http;
        if (ctx->cancelled)
            return out;
        out.resumed = ctx->consumeWake(sleepTimeMs());
        if (out.resumed)
            log->add("resume=1 recheck=network_session_quota");
        out.snap.paused = f.paused;
        out.snap.loggedOut = f.loggedOut;
        if (f.keepWifi && resumeConnectedWifi(f.adapter, f.ssid, ctx->cancelled))
            ctx->wifiRetry = {};
        const auto start = Clock::now();
        // Request flags can change without throwing away the authenticated WinHTTP session.
        http.setDisableKeepAlive(f.disableKeepAlive);
        const bool prepared = http.prepare();
        log->add("network prepare ms=" + std::to_string(
                     std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - start).count()) +
                 (prepared ? " ok" : " error=" + http.error()));
        if (!prepared) {
            ctx->core.networkLost();
            if (!ctx->cancelled && f.keepWifi && r.action == Action::Tick && !f.adapter.empty() &&
                !f.ssid.empty() && Clock::now() >= ctx->wifiRetry && !wifiPaused(f.adapter, f.ssid)) {
                ctx->wifiRetry = Clock::now() + 30s;
                reconnectWifi(f.adapter, f.ssid, ctx->cancelled);
            }
            out.snap.error = true;
            out.adapterUnavailable = http.error() == "Selected network adapter unavailable";
            out.snap.message = networkMessage(http.error(), r.russian);
            return out;
        }
        out.ip = r.localIp = http.localIp();
        out.remote = http.serverIp();
        out.network = http.networkId();
        if (removal && (out.resumed || removal->expected.ip != out.ip)) {
            out.snap.error = true;
            out.snap.message = r.russian ? "Подключение изменилось" : "Connection changed";
            return out;
        }
        if (r.action != Action::Probe && f.network != out.network) {
            http.clearCookies();
            ctx->core.networkLost();
            out.snap.error = true;
            out.snap.message = r.russian ? "Другая сеть. Войдите вручную" : "Network changed. Sign in manually";
            return out;
        }
        if (!http.identified())
            r.options.autoLogin = false;
        auto transport = [&](auto& method, auto& path, auto& body) {
            if (ctx->cancelled || ctx->wakePending(sleepTimeMs()))
                return Response{};
            auto reply = log->request(http, method, path, body, [&] {
                return ctx->cancelled || ctx->wakePending(sleepTimeMs());
            });
            // A read started before sleep cannot establish ownership after wake.
            // Keep POST results: the server may already have applied the action.
            if (method == "GET" && (ctx->cancelled || ctx->wakePending(sleepTimeMs())))
                return Response{};
            // Pair the physical counters with the response containing freeQuotaUsed,
            // before slower optional usage or wallet requests can skew the interval.
            if (measure && !out.trafficUtc && reply.status == 200 &&
                path.starts_with("/api/v1/Internet/Traffic/Me/Quota?")) {
                out.trafficElapsed = GetTickCount64() / 1000;
                out.trafficUtc = std::time(nullptr);
                try {
                    out.counters = sampleTraffic(out.ip, out.network.substr(0, out.network.find('|')));
                } catch (...) {
                    out.counters = {};
                }
            }
            return reply;
        };
        if (r.action != Action::Probe && r.action != Action::Logout && r.action != Action::Login &&
            r.action != Action::ChangePassword && r.options.autoLogin && r.options.remember &&
            !f.encrypted.empty()) {
            try {
                r.password = unprotect(f.encrypted);
            } catch (...) {
                r.options.autoLogin = false;
            }
        }
        out.snap = ctx->core.run(r, transport);
        if (readMacs && out.snap.trusted && out.snap.authenticated && out.snap.ownerKnown &&
            out.snap.devicesKnown && out.snap.devicesRead && !ctx->cancelled) {
            try {
                out.macs = deviceMacs(out.ip, out.snap.devices);
            } catch (...) {
                // Neighbor information is optional and must not affect the session.
            }
        }
        // Apply the same physical driver and VPN exclusions as the adapter chooser.
        if (measure) {
            try {
                auto guid = out.network.substr(0, out.network.find('|'));
                if (guid != knownAdapter || out.resumed) {
                    const auto physical = adapters();
                    if (std::none_of(physical.begin(), physical.end(), [&](const auto& item) {
                            return item.id == guid;
                        }))
                        guid.clear();
                }
                if (guid.empty())
                    out.counters = {"", "", "Physical adapter unknown"};
                out.physicalAdapter = std::move(guid);
            } catch (...) {
                out.counters = {"", "", "Physical adapter unavailable"};
            }
        }
        if (r.action == Action::Logout || !out.snap.trusted || out.snap.passwordChanged)
            http.clearCookies();
        if (!out.snap.reachable)
            out.reason = networkMessage(http.error(), r.russian);
        return out;
    });
    if (a != Action::Tick)
        refreshView();
}
void Frame::apply(Result result) {
    if (closing)
        return;
    if (result.sleepWork) {
        tick = {};
        flushDebug();
        return;
    }
    auto& p = profile();
    auto& s = result.snap;
    auto a = pending;
    debugLog->add(std::string("action=") + actionName(a) + " error=" + std::to_string(s.error) +
                  " reachable=" + std::to_string(s.reachable) + " authenticated=" + std::to_string(s.authenticated) +
                  " ownerKnown=" + std::to_string(s.ownerKnown) + " connected=" + std::to_string(s.connected) +
                  " quotaKnown=" + std::to_string(s.quotaKnown) + " quotaBlocked=" + std::to_string(s.quotaBlocked) +
                  " remainingSec=" + std::to_string(s.remaining) + " nextRenewSec=" + std::to_string(s.nextRenew));
    if (!s.debug.empty())
        debugLog->add(s.debug);
    flushDebug();
    if (a == Action::Probe && !result.source) {
        probeInfo =
            s.error ? W(s.message)
                    : W(s.message) + "   " + value(s.vessel) + "   " + W(result.ip) + W(" → ") + W(result.remote);
        record(s.error ? 3 : 1, W(s.message));
        refreshView();
        return;
    }
    if (result.source != session || !session || session->cancelled || logoutIntent) {
        refreshView();
        return;
    }
    if (a == Action::Logout) {
        cancelSession();
        state = {};
        state.loggedOut = state.paused = true;
        state.message = s.error ? S(T("Signed out locally. Server did not confirm logout.",
                                      "Локальный выход выполнен. Сервер не подтвердил выход."))
                                : s.message;
        record(s.error ? 2 : 1, W(state.message));
        renderLists();
        refreshView();
        return;
    }
    if (a == Action::Connect || a == Action::Disconnect || a == Action::Login || s.acceptedStop)
        session->wakeLoginPending = false;
    if (s.wakeLoginAccepted)
        session->wakeLoginPending = true;
    if (session->wake) {
        if (a == Action::Login || a == Action::ChangePassword || a == Action::Probe) {
            secret.clear();
            nextSecret.clear();
        }
        refreshView();
        return;
    }
    if (s.loggedOut || s.passwordChanged || (s.reachable && (!s.authenticated || !s.trusted)) ||
        (s.authenticated && (s.email != state.email || s.shipKey != state.shipKey)))
        cancelHistory(true);
    else if (result.resumed || ip != result.ip || !s.reachable)
        cancelHistory(false);
    if (ip != result.ip || result.resumed)
        forgetComputerNames();
    ip = result.ip;
    remote = result.remote;
    if (!s.changed) {
        state = std::move(s);
        refreshView();
        return;
    }
    if (s.reachable)
        updated = now();
    if (a == Action::Probe) {
        if (!s.error && !s.shipKey.empty()) {
            if (p.trusted != s.shipKey || p.network != result.network) {
                auto msg = W(p.server) + "   " + W(remote) + "\n" + W(s.shipKey) + "\n\n";
                if (!W(p.server).Lower().StartsWith("https://"))
                    msg += T("HTTP sends credentials without encryption. Use only a trusted network.\n",
                             "HTTP передаёт пароль без шифрования. Используйте только доверенную сеть.\n");
                const bool saved = !p.encrypted.empty() && p.draft.protectedPassword.empty();
                if (!ask(msg + (saved ? T("Trust this server and sign in with the saved password?",
                                          "Доверять этому серверу и войти с сохранённым паролем?")
                                      : T("Trust this server and sign in?", "Доверять этому серверу и войти?")))) {
                    secret.clear();
                    cancelSession();
                    refreshView();
                    return;
                }
                p.verifiedAccountKey.clear();
                p.trusted = s.shipKey;
                p.network = result.network;
                p.loggedOut = true; // Verify the new binding before enabling automatic sign-in.
                save();
            }
            run(Action::Login, {}, true, result.connectAfterLogin ? FollowUp::Connect : FollowUp::None);
            return;
        }
        secret.clear();
    }
    if (a == Action::Login || a == Action::ChangePassword) {
        if ((a == Action::Login && s.authenticated) || s.passwordChanged) {
            p.manualLogout = false;
            p.draft = {};
            dirty = false;
            p.encrypted.clear();
            if (p.remember)
                try {
                    p.encrypted = protect(s.passwordChanged ? nextSecret : secret);
                } catch (...) {
                    record(3, T("Password was not saved", "Пароль не сохранён"));
                }
            if (s.authenticated && book->GetSelection() != 2)
                book->ChangeSelection(0);
        }
        secret.clear();
        nextSecret.clear();
        save();
    }
    if (a == Action::Login && !s.authenticated)
        s.loggedOut = s.loggedOut || p.loggedOut;
    if (a != Action::Probe && p.paused && !s.paused) {
        p.paused = false;
        p.pausedSession = 0;
    }
    if (s.loggedOut != p.loggedOut && a != Action::Probe) {
        p.loggedOut = s.loggedOut;
        save();
    }
    auto& old = state;
    if (s.connected && old.connected && s.quotaKnown && old.carrierId && old.carrierId != s.carrierId) {
        auto name = W(s.provider).Left(64);
        name.Replace("\r", " ");
        name.Replace("\n", " ");
        record(0, T("Server channel changed: ", "Канал сервера изменился: ") + name);
    }
    const bool waiting = result.adapterUnavailable && a == Action::Tick;
    if (waiting)
        s.message = S(T("Waiting for the selected network adapter", "Ожидание выбранного сетевого адаптера"));
    const auto notice = session->connectionNotice(old, s);
    const bool wakeRestored = notice == Session::Notice::WakeRestored;
    const bool connectedNotice = wakeRestored || notice == Session::Notice::Connected || notice == Session::Notice::Restored;
    const auto connectedText = T("Connected", "Подключено");
    if (wakeRestored)
        notify(2, T("Connection restored after sleep", "Подключение восстановлено после сна"));
    else if (connectedNotice)
        notify(notice == Session::Notice::Restored ? 2 : 0, connectedText);
    else if (notice == Session::Notice::Lost)
        notify(1, waiting ? W(s.message) : !s.ownerKnown && s.error && !s.loggedOut
                      ? T("Could not verify the session with Dualog", "Не удалось проверить сессию в Dualog")
                      : T("Connection lost", "Связь потеряна"));
    else if (notice == Session::Notice::Pending)
        debugLog->add("connection notification deferred until next check");
    if (!s.lastRenew.empty() && s.lastRenew != old.lastRenew)
        notify(3, T("Session renewed", "Сессия продлена"));
    if (s.error && s.message != old.message &&
        (a == Action::Renew || s.message.find("Renew") != std::string::npos ||
         s.message.find("родлен") != std::string::npos))
        notify(4, W(s.message));
    if (s.quotaKnown && s.volumeEnabled && s.limit - s.used <= p.warning && !s.quotaBlocked &&
        (!old.quotaKnown || old.limit - old.used > p.warning))
        notify(5, T("Low free quota", "Осталось мало трафика"));
    if (s.quotaBlocked && !old.quotaBlocked)
        notify(6, T("Quota limit reached", "Достигнут лимит квоты"));
    if (!s.quotaBlocked && s.quotaKnown && old.quotaBlocked)
        notify(7, T("Quota available", "Квота доступна"));
    if (s.loginFailed && !old.loginFailed)
        notify(8, W(s.message));
    if (!s.message.empty() && (a != Action::Tick || s.message != old.message) &&
        !(connectedNotice && !s.error && W(s.message) == connectedText) &&
        !(waiting && (notice == Session::Notice::Pending || notice == Session::Notice::Lost)))
        record(s.error && !waiting ? 3 : 0, W(s.message));
    if (!result.reason.empty() && s.message != old.message)
        record(2, W(result.reason));
    if (result.resumed || result.physicalAdapter != trafficAdapter || (!old.connected && s.connected))
        nextMeter = nextApps = {};
    state = std::move(s);
    if (state.devicesRead || result.resumed)
        peerMacs = std::move(result.macs);
    if (a != Action::Probe)
        trafficUpdate(&result);
    renderLists();
    refreshView();
    if (a == Action::Disconnect && result.removal) {
        if (!result.resumed && result.removal->confirmed(prefs.active, ip, state))
            eraseProfile();
        else
            tell(T("Disconnect not confirmed. The profile was kept.",
                   "Отключение не подтверждено. Профиль сохранён."));
        return;
    }
    // The portal cookie may have expired since the last successful poll.
    if (a == Action::Connect && state.signInRequired && !state.authenticated && !state.error) {
        testServer(true, true);
        return;
    }
    if (a == Action::Wallet && state.authenticated) {
        auto text = T("Balance  ", "Баланс  ") +
                    (state.balance >= 0 ? wxString::Format("%.2f ", state.balance) : W("— ")) + W(state.currency) +
                    "\n\n";
        for (auto& t : state.transactions)
            text += W(t.date) + "   " + W(t.type) + wxString::Format("   %.2f\n", t.amount);
        if (state.transactions.empty())
            text += state.error ? W(state.message) : T("No transactions", "Операций нет");
        auto dialog = new wxDialog(this, wxID_ANY, T("My wallet", "Кошелёк"), wxDefaultPosition,
                                   FromDIP(wxSize(460, 370)), wxDEFAULT_DIALOG_STYLE | wxRESIZE_BORDER);
        auto z = new wxBoxSizer(wxVERTICAL);
        dialog->SetSizer(z);
        z->Add(new wxTextCtrl(dialog, wxID_ANY, text, wxDefaultPosition, wxDefaultSize,
                              wxTE_READONLY | wxTE_MULTILINE),
               1, wxEXPAND | wxALL, 10);
        z->Add(dialog->CreateButtonSizer(wxOK), 0, wxALL | wxALIGN_RIGHT, 8);
        const bool previousModal = modal;
        modal = false;
        showResizable(*dialog, "wallet");
        dialog->Destroy();
        modal = previousModal;
    }
    if (state.changeRequired && a == Action::Login)
        password();
}
void Frame::scanNetwork(bool initial) {
    scan = Clock::now() + 5s;
    if (demo || dirty || busy() || !prefs.autoProfile || prefs.profiles.size() < 2)
        return;
    auto view = currentNetwork(prefs);
    if (initial || networkKey != view.key) {
        checkingProfile = -1;
        manualProfile = false;
        nextProfileProbe = {};
        networkKey = std::move(view.key);
    }
    if (manualProfile || profileCheck.valid() || Clock::now() < nextProfileProbe)
        return;
    int candidate = switchCandidate(prefs, std::move(view.nets), !initial && session && !state.reachable,
                                    state.authenticated);
    if (candidate < 0 || candidate == prefs.active)
        return;
    const auto& f = prefs.profiles[candidate];
    checkingProfile = candidate;
    startupCheck = initial;
    nextProfileProbe = Clock::now() + 30s;
    // A separate, anonymous client validates both the route and installation.
    // No credentials, cookies or mutations cross profiles.
    profileCheck = std::async(std::launch::async, [candidate, server = f.server, adapter = f.adapter,
                                                   ssid = f.ssid, network = f.network, ship = f.trusted,
                                                   disableKeepAlive = f.disableKeepAlive, log = debugLog] {
        try {
            Client http(server, adapter, ssid, disableKeepAlive);
            if (!http.prepare() || !http.identified() || http.networkId() != network)
                return -1;
            Request probe;
            probe.action = Action::Probe;
            auto verified = Core().run(probe, [&](auto& method, auto& path, auto& body) {
                if (method != "GET" || path != "/api/v1/Ship" || !body.empty())
                    return Response{};
                return log->request(http, method, path);
            });
            return verified.reachable && !verified.error && verified.shipKey == ship ? candidate : -1;
        } catch (...) {
            return -1;
        }
    });
}
void Frame::finishProfileCheck() {
    if (!profileCheck.valid() || profileCheck.wait_for(0s) != std::future_status::ready || busy() || !IsEnabled())
        return;
    const int index = profileCheck.get();
    startupCheck = false;
    const int expected = checkingProfile;
    checkingProfile = -1;
    if (index < 0 || index != expected || index == prefs.active || size_t(index) >= prefs.profiles.size() ||
        dirty || manualProfile || !prefs.autoProfile)
        return;
    auto view = currentNetwork(prefs);
    if (view.key != networkKey ||
        switchCandidate(prefs, std::move(view.nets), session && !state.reachable, state.authenticated) != index) {
        scan = nextProfileProbe = {};
        return;
    }
    prefs.active = index;
    loadProfile(false);
    record(0, T("Switched network profile", "Выбран профиль по подключённой сети"));
}
void Frame::poll() {
    if (modal || closing)
        return;
    if (suspendUntil != Clock::time_point{}) {
        if (Clock::now() < suspendUntil)
            return;
        resumeSleep(true);
        tick = {};
    }
    struct Guard {
        bool& flag;
        ~Guard() { flag = false; }
    } guard{modal};
    modal = true;
    try {
        flushDebug();
        if (job.valid() && job.wait_for(0s) == std::future_status::ready) {
            auto result = job.get();
            tick = Clock::now() + (result.ip.empty() ? 5s : 1s);
            apply(std::move(result));
        }
        dispatchLogout();
        if (!busy())
            pollHistory();
        if (nameLookup.valid() || (!demo && (prefs.trafficLog || (book->GetSelection() == 1 && !prefs.compact))))
            updateDeviceNames();
        modal = false;
        reopenSettings();
        updatePoll();
        modal = true;
        if (demo || busy() || closing)
            return;
        auto t = Clock::now();
        if (refreshPending) {
            refreshPending = false;
            if (session)
                session->core.refreshSoon();
            tick = {};
        }
        if (t >= scan && IsEnabled())
            scanNetwork(false);
        finishProfileCheck();
        if ((pendingSettings >= 0 && IsEnabled()) || startupCheck || dispatchUsage())
            return;
        auto& p = profile();
        if (t >= tick && (!dirty || session) && !p.trusted.empty() && !p.loginBlocked() &&
            ((p.automation.autoLogin && !p.encrypted.empty()) || state.authenticated || p.keepWifi || session)) {
            tick = t + 1s;
            if (session && !session->wake && !session->core.due() && !ip.empty()) {
                state = session->core.countdown();
                refreshView();
            } else
                run(Action::Tick);
        }
        if (prefs.trafficLog && !busy())
            trafficTimer();
        if (!checking.valid() && !downloading.valid() && !offerOpen && prefs.frequency && state.connected &&
            own() && !state.quotaBlocked && state.quotaKnown && t >= retryCheck &&
            std::time(nullptr) - prefs.checked >= 86400LL * prefs.frequency)
            updates(false);
    } catch (...) {
        secret.clear();
        nextSecret.clear();
        record(3, T("Operation failed", "Сбой операции"));
        tick = Clock::now() + 15s;
        refreshView();
    }
}
} // namespace quota
