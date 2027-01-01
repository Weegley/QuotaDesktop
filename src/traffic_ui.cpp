#include "ui.h"
#include <ctime>

namespace quota {
std::string Frame::trafficAccountKey() {
    const auto& p = profile();
    if (p.username.empty() || p.trusted.empty())
        return {};
    // Bind to the ship and canonical account, never to a Windows adapter or a session ID.
    // Keep the last verified identity during transient API failures.
    auto login = p.trusted + '\n' + S(W(p.username).Lower());
    if (login != verifiedLogin) {
        verifiedLogin = login;
        verifiedAccount.clear();
    }
    if (state.trusted && state.authenticated && !state.email.empty())
        verifiedAccount = S(W(state.email).Lower());
    // An unverified user name may be an alias. Never save a second whitelist under it.
    if (verifiedAccount.empty())
        return {};
    try {
        auto key = Sha256(p.trusted + '\n' + verifiedAccount);
        if (p.remember && state.trusted && state.authenticated)
            profile().verifiedAccountKey = key;
        return key;
    } catch (...) {
        return {};
    }
}

void Frame::forgetComputerNames() {
    computerNames.clear();
    peerMacs.clear();
    nameTarget = {};
}

void Frame::updateDeviceNames() {
    if (nameLookup.valid()) {
        if (nameLookup.wait_for(0s) != std::future_status::ready)
            return;
        auto name = nameLookup.get();
        if (nameTarget.id) {
            const bool found = !name.empty();
            computerNames[nameTarget.id] = {nameTarget.ip, name};
            if (found) {
                if (prefs.trafficLog && trafficWriter && own() && state.devicesKnown)
                    trafficWriter->enqueue(traffic.nameResolved(std::time(nullptr), nameTarget.ip, name));
                renderLists();
            }
            nameTarget = {};
        }
    }
    const bool viewing = devices->IsShownOnScreen() && !IsIconized() && IsEnabled();
    if (demo || !own() || !state.devicesKnown || ip.empty() || (!prefs.trafficLog && !viewing))
        return;
    // Resolve only listed peers, one at a time. Cache misses too, so ordinary
    // list refreshes never repeat a lookup for the same session.
    for (const auto& peer : state.devices) {
        if (peer.ip == ip || peer.ip.find(':') != std::string::npos || computerNames.contains(peer.id))
            continue;
        nameTarget = peer;
        try {
#ifdef QUOTA_GUI_UPGRADE_TEST
            std::promise<std::string> response;
            response.set_value("TEST-PC");
            nameLookup = response.get_future();
            ++testNameRequests;
#else
            nameLookup = std::async(std::launch::async, [target = peer.ip, local = ip, binding = profile().network] {
                try {
                    return computerNameAt(target, local, binding);
                } catch (...) {
                    return std::string{};
                }
            });
#endif
        } catch (...) {
            computerNames[peer.id] = {peer.ip, {}};
            nameTarget = {};
        }
        break;
    }
}

void Frame::alertDevices(const std::vector<Device>& additions) {
    if (additions.empty())
        return;
    auto title = T("New device connected", "Новое устройство в сети");
    auto accountName = W(profile().username).Left(64);
    accountName.Replace("\r", " ");
    accountName.Replace("\n", " ");
    auto body = T("Account: ", "Учётная запись: ") + accountName + "\n";
    body += T("IP address: ", "IP-адрес: ") + W(additions.front().ip);
    if (additions.size() > 1) {
        title = T("New devices connected", "Новые устройства в сети");
        for (size_t i = 1; i < additions.size(); ++i) {
            if (body.size() > 108) {
                body += wxString::Format(" (+%u)", unsigned(additions.size() - i));
                break;
            }
            body += ", " + W(additions[i].ip);
        }
    }
    body += T("\nConnected devices: ", "\nПодключено устройств: ") +
            wxString::Format("%u", unsigned(state.devices.size()));
    if (state.maxDevices > 0)
        body += T(" of ", " из ") + wxString::Format("%d", state.maxDevices);
    const auto& since = additions.front().since;
    if (additions.size() == 1 && validUtc(since)) {
        const auto date =
            ru ? since.substr(8, 2) + "." + since.substr(5, 2) + "." + since.substr(0, 4) : since.substr(0, 10);
        body += T("\nSession started: ", "\nНачало сессии: ") + W(date + " " + since.substr(11, 5) + " UTC");
    }
#ifdef QUOTA_GUI_UPGRADE_TEST
    testDeviceAlert = title + "\n" + body;
#endif
    if (tray)
        tray->ShowBalloon(title, body.Left(255));
}

void Frame::trafficError() {
    if (Clock::now() >= trafficErrorAfter) {
        trafficErrorAfter = Clock::now() + 5min;
        record(2, T("Traffic monitoring failed. Check the log folder.",
                    "Сбой мониторинга трафика. Проверьте папку журналов."));
    }
}

static std::string checkpointDetails(const CheckpointDecision& decision) {
    auto status = [](const char* error) {
        return error ? std::string("rejected:") + error : std::string("accepted");
    };
    return " quota=" + status(decision.quotaError) + " adapter=" + status(decision.adapterError);
}

void Frame::finishTraffic() {
    if (demo)
        return;
    const char* reason = "prepare_failed";
    CheckpointDecision decision;
    try {
        auto saved = prefs.trafficLog ? traffic.checkpoint(&decision) : std::nullopt;
        const bool carry = prefs.trafficLog && !saved && restartSample;
        if (carry) {
            saved = restartSample;
            saved->session = 0;
            decision = {nullptr, "waiting_for_fresh_quota"};
        }
        if (saved && saved->session) {
            if (trafficInterrupted)
                decision.adapterError = "network_discontinuity";
            else if (!own())
                decision.adapterError = "ownership_unverified";
            else if (!state.connected)
                decision.adapterError = "disconnected";
            else if (saved->accountKey != trafficAccountKey())
                decision.adapterError = "account_changed";
            else if (saved->session != state.sessionId)
                decision.adapterError = "session_changed";
            else if (saved->carrier != state.carrierId)
                decision.adapterError = "carrier_changed";
            else if (saved->guid != trafficAdapter)
                decision.adapterError = "adapter_changed";
            if (decision.adapterError)
                saved->session = 0;
        }
        trafficUpdate(nullptr, true);
        reason = "no_writer";
        if (trafficWriter)
            trafficWriter->finish(saved, &reason);
        if (prefs.trafficLog)
            debugLog->add(std::string("traffic checkpoint write=") + reason + checkpointDetails(decision) +
                          (carry ? " carried_forward=1" : "") +
                          (saved ? " sampleUtc=" + std::to_string(saved->utc) : ""));
    } catch (...) {
        debugLog->add(std::string("traffic checkpoint write=") + reason);
        trafficError();
    }
}

void Frame::trafficUpdate(const Result* result, bool stop, bool fallback) {
    const bool logging = prefs.trafficLog && !stop;
    const bool alerts = prefs.notifyDevices && !stop;
    if (demo)
        return;
    try {
        const auto key = trafficAccountKey();
        appAccount = !key.empty() && state.trusted && state.authenticated && !state.loggedOut
                         ? AppAccount{key, verifiedAccount} : AppAccount{};
        if (!monitoring && !logging && !alerts)
            return;
        const bool starting = !monitoring;
        monitoring = logging || alerts;
        static const Whitelist empty;
        const auto list = prefs.whitelists.find(key);
        const bool verified = result && state.trusted && state.authenticated && state.reachable && !key.empty();
        const bool paired = verified && state.quotaKnown && state.quotaRead && result->trafficUtc;
        if (restartSample && (!logging || (verified && (key != restartSample->accountKey ||
                (state.carrierRead && state.carrierId != restartSample->carrier))))) {
            const char* reason = !logging ? (stop ? "shutdown" : "logging_disabled") :
                                 key != restartSample->accountKey ? "account_changed" : "carrier_changed";
            if (!stop)
                debugLog->add("traffic checkpoint restore" + checkpointDetails({reason, "quota_rejected"}));
            restartSample.reset();
        }
        // Waiting for Wi-Fi can invalidate local counters, never the server's cumulative usage.
        if (restartSample && restartSample->session) {
            const char* reason = nullptr;
            if (!starting && trafficInterrupted)
                reason = "network_discontinuity";
            else if (result) {
                if (result->resumed)
                    reason = "wake_detected";
                else if (!state.reachable)
                    reason = "server_unreachable";
                else if (result->physicalAdapter != restartSample->guid)
                    reason = "adapter_changed";
                else if (ip != restartSample->ip)
                    reason = "ip_changed";
                else if (state.ownerKnown && state.sessionId != restartSample->session)
                    reason = "session_changed";
            }
            if (reason) {
                debugLog->add(std::string("traffic checkpoint pending adapter=rejected:") + reason);
                restartSample->session = 0;
            }
        }
        if (result) {
            // Initial adapter discovery is checked against the saved GUID by TrafficMonitor.
            if (ip.empty() ||
                (result->physicalAdapter != trafficAdapter && !(restartSample && trafficAdapter.empty())))
                trafficInterrupted = true;
            trafficAdapter = result->physicalAdapter;
        }
        const Id observedUtc = std::time(nullptr);
        bool comparisonActive = false;
        if (appsEnabled()) {
            const bool sameAdapter = appAdapter.empty() || appAdapter == monitorAdapter();
            comparisonActive = sameAdapter && own() && state.connected && !appAccount.key.empty() &&
                               !trafficAdapter.empty() && trafficAdapter == monitorAdapter();
            appTimeline.select(observedUtc, sameAdapter && own() && state.connected ? appAccount : AppAccount{});
        }
        // Profile changes must be visible even before authentication. The whitelist
        // itself is always looked up by the separate verified account key above.
        const auto identity = profile().trusted + '\n' + S(W(profile().username).Lower());
        TrafficInput input{identity,
                           profile().username,
                           ip,
                           paired ? result->trafficUtc : std::time(nullptr),
                           paired ? result->trafficElapsed : Id(GetTickCount64() / 1000),
                           logging,
                           alerts,
                           trafficInterrupted,
                           paired,
                           verified && state.ownerKnown && state.devicesRead && state.devicesKnown,
                           result != nullptr,
                           state,
                           list == prefs.whitelists.end() ? empty : list->second,
                           {},
                           fallback};
        if (logging && input.freshDevices) {
            input.macs = peerMacs;
            for (const auto& d : state.devices) {
                if (own() && d.id == state.sessionId && d.ip == ip)
                    input.computerNames.emplace(d.id, localComputerName());
                else if (auto it = computerNames.find(d.id); it != computerNames.end() && it->second.ip == d.ip)
                    input.computerNames.emplace(d.id, it->second.name);
            }
        }
        input.comparisonActive = comparisonActive;
        input.resumed = result ? result->resumed : fallback && session && session->wake;
        if (logging && paired)
            input.counters = result->counters;
        else if (logging && (fallback || result) && (input.resumed || traffic.needsSample(input.elapsed))) {
            if (!trafficAdapter.empty())
                input.counters = sampleTraffic(ip, trafficAdapter);
            else if (result)
                input.counters.note = result->counters.note;
        }
        if (logging) {
            input.accountKey = key;
            if (auto bias = sleepTimeMs())
                input.sleepMs = static_cast<Id>(*bias);
        }
        auto output = traffic.update(input, restartSample ? &*restartSample : nullptr);
        if (startupApps.waiting()) {
            if (paired && restartSample && output.restartAccountConfirmed && !output.restoration.quotaError &&
                !output.restoration.adapterError)
                // The quota reading may precede the UI sign-in by several seconds.
                finishStartupApps(observedUtc);
            else if (paired || !restartSample || !restartSample->session || stop || trafficInterrupted ||
                     input.resumed || (result && state.ownerKnown && (!state.connected || state.foreign)))
                finishStartupApps();
        }
        if (paired && restartSample) {
            debugLog->add("traffic checkpoint restore" + checkpointDetails(output.restoration) +
                          " sampleUtc=" + std::to_string(restartSample->utc) +
                          " currentUtc=" + std::to_string(input.utc));
            restartSample.reset();
        }
        trafficInterrupted = false;
        alertDevices(output.alerts);
        if (!output.rows.empty()) {
            if (!trafficWriter)
                trafficWriter = std::make_unique<TrafficWriter>(trafficLogDirectory());
            for (auto& row : output.rows) {
                if (prefs.appLog && logging && row[1] == "Sample") {
                    const auto scope = key.empty() ? AppAccount{} : AppAccount{key, verifiedAccount};
                    if (output.restartAccountConfirmed)
                        debugLog->add("traffic comparison account=restored sampleUtc=" + std::to_string(input.utc));
                    for (const auto& [part, owner] :
                         splitComparison(row, scope, appTimeline, input.utc, output.restartAccountConfirmed))
                        compareApps(part, owner);
                }
                trafficWriter->enqueue(std::move(row));
            }
        }
        if (trafficWriter && trafficWriter->takeError())
            trafficError();
        else if (trafficWriter && trafficWriter->retrying() && Clock::now() >= trafficErrorAfter) {
            trafficErrorAfter = Clock::now() + 5min;
            record(2, T("Traffic CSV is locked. Retrying. Close the file before exiting.",
                        "CSV расхода занят. Повторяю запись. Закройте файл до выхода из программы."));
        }
    } catch (...) {
        trafficInterrupted = true;
        trafficError();
    }
}

void Frame::trafficTimer() {
    // A normal quota poll takes precedence. During long quota holds this path only
    // reads local counters, without waking Core or attempting authentication.
    const Id elapsed = GetTickCount64() / 1000;
    const int grace = state.quotaKnown && !state.quotaBlocked ? 4 : 0;
    if (traffic.needsSample(elapsed - grace))
        trafficUpdate(nullptr, false, true);
}
} // namespace quota
