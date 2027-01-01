#include "ui.h"
#include "collector_task.h"
#include <dwmapi.h>
#include <cmath>
#include <wx/snglinst.h>
#include <wx/modalhook.h>
namespace quota {
namespace {
const wchar_t* instanceMarker(bool demo) {
    return demo ? L"Weegley.QuotaDesktop.Demo" : L"Weegley.QuotaDesktop.Main";
}
BOOL CALLBACK activateInstance(HWND window, LPARAM demo) {
    if (!GetPropW(window, instanceMarker(demo != 0)))
        return TRUE;
    PostMessageW(window, WM_APP + 74, 0, 0);
    return FALSE;
}
} // namespace
Tray::Tray(Frame& f) : owner(f) {
    Bind(wxEVT_TASKBAR_LEFT_DCLICK, [this](auto&) { owner.restore(); });
}
wxMenu* Tray::CreatePopupMenu() {
    if (!owner.IsEnabled() || owner.closing)
        return nullptr;
    auto m = new wxMenu;
    auto& f = owner;
    auto item = [&](wxString title, std::function<void()> fn, bool enabled = true, int checked = -1) {
        auto id = wxWindow::NewControlId();
        auto w = m->Append(id, title, "", checked == -1 ? wxITEM_NORMAL : wxITEM_CHECK);
        if (checked != -1)
            w->Check(checked != 0);
        w->Enable(enabled);
        m->Bind(wxEVT_MENU, [fn](auto&) { fn(); }, id);
    };
    item(f.T("Show", "Открыть"), [&f] { f.restore(); });
    item(
        f.T("Compact", "Компактный"),
        [&f] {
            f.restore();
            f.toggle();
        },
        true, f.prefs.compact);
    m->AppendSeparator();
    item(
        f.quick->GetLabel(), [&f] { f.run(f.state.connected ? Action::Disconnect : Action::Connect); },
        f.quick->IsEnabled());
    item(f.renew->GetLabel(), [&f] { f.run(Action::Renew); }, f.renew->IsEnabled());
    auto toggleAutomation = [&](wxString label, bool Automation::* field) {
        item(
            label,
            [&f, field, index = f.prefs.active] {
                if (!f.ready() || f.prefs.active != index)
                    return;
                auto& profile = f.profile();
                auto& enabled = profile.automation.*field;
                enabled = !enabled;
                f.refreshPending = true;
                f.save();
                f.refreshView();
            },
            !f.busy(), f.profile().automation.*field);
    };
    toggleAutomation(f.T("Keep session alive", "Поддерживать сессию"), &Automation::keepAlive);
    toggleAutomation(f.T("Auto reconnect", "Восстанавливать связь"), &Automation::autoReconnect);
    m->AppendSeparator();
    item(
        f.T("General settings", "Общие настройки"),
        [&f] {
            f.restore();
            f.prefsDialog();
        },
        !f.busy());
    item(f.T("Exit", "Завершить"), [&f] { f.quit(); });
    return m;
}
Frame::Frame(Preferences p, bool demoMode, bool test, bool afterUpdate, bool recovered)
    : wxFrame(nullptr, wxID_ANY, wxString("Quota Desktop v" QUOTA_VERSION) + (demoMode ? " [DEMO]" : ""),
              wxDefaultPosition, wxDefaultSize, wxDEFAULT_FRAME_STYLE & ~(wxRESIZE_BORDER | wxMAXIMIZE_BOX)),
      prefs(std::move(p)), demo(demoMode), testing(test) {
    if (!testing)
        SetPropW(HWND(GetHandle()), instanceMarker(demo), GetHandle());
    icon.CreateFromHICON(
        (WXHICON)LoadImageW(GetModuleHandleW(nullptr), MAKEINTRESOURCEW(101), IMAGE_ICON, 32, 32, 0));
    SetIcon(icon);
    // WS_EX_CONTEXTHELP would remove the native Minimize button. Keep the
    // caption intact and own this non-activating tool window with the frame.
    helpButton = CreateWindowExW(WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE, L"BUTTON", L"?", WS_POPUP | BS_OWNERDRAW,
                                 0, 0, 0, 0, HWND(GetHandle()), nullptr, GetModuleHandleW(nullptr), nullptr);
    wxAcceleratorEntry helpKey(wxACCEL_NORMAL, WXK_F1, wxID_HELP);
    SetAcceleratorTable(wxAcceleratorTable(1, &helpKey));
    Bind(wxEVT_MENU, [this](wxCommandEvent&) { helpMenu(); }, wxID_HELP);
    if (prefs.pin)
        ToggleWindowStyle(wxSTAY_ON_TOP);
    if (!testing)
        tray = std::make_unique<Tray>(*this);
    const bool resume = afterUpdate && prefs.resumeVersion == QUOTA_VERSION &&
                        prefs.resumeTab >= 0 && prefs.resumeTab < 5;
    const auto tab = prefs.resumeTab;
    const auto settings = prefs.resumeSettings;
    const bool compact = prefs.compact;
    if (!demo && !testing && afterUpdate && prefs.resumeVersion == QUOTA_VERSION)
        CallAfter([this] { offerCollectorUpdate(); });
    prefs.resumeVersion.clear();
    prefs.resumeTab = prefs.resumeSettings = -1;
    build();
    if (!demo) {
        const char* reason = "directory_unavailable";
        try {
            auto saved = takeTrafficCheckpoint(trafficLogDirectory(), &reason);
            if (prefs.trafficLog)
                restartSample = std::move(saved);
            if (prefs.trafficLog || saved)
                debugLog->add(std::string("traffic checkpoint read=") + reason +
                              (!prefs.trafficLog ? " discarded=logging_disabled" :
                               restartSample ? " sampleUtc=" + std::to_string(restartSample->utc) : ""));
        } catch (...) {
            debugLog->add(std::string("traffic checkpoint read=") + reason);
            trafficError();
        }
    }
    if (demo)
        demoConnectedUser = profile().username;
    loadProfile(false);
    if (resume) {
        prefs.compact = compact;
        book->SetSelection(tab);
        position();
        if (settings >= 0 && settings < 3) {
            pendingSettings = settings;
            CallAfter([this] { reopenSettings(); });
        }
    }
    scanNetwork(true);
    record(0, T("Application started", "Приложение запущено"));
    if (recovered) {
        record(2, T("Client restarted after a crash", "Клиент перезапущен после сбоя"));
        // Do not rearm immediately if the same startup fault repeats.
        clientWatch.defer(GetTickCount64() + 60000);
    }
    if (!demo && prefs.startup && !setStartup(true))
        record(2, T("Startup registration failed", "Ошибка автозапуска"));
    Bind(wxEVT_TIMER, [this](auto&) { monitorTick(); poll(); });
    Bind(wxEVT_DPI_CHANGED, [this](wxDPIChangedEvent& e) {
        e.Skip();
        // Let wxWidgets rescale native fonts and child windows first.
        CallAfter([this] {
            if (!closing && !IsIconized())
                position(true);
        });
    });
    Bind(wxEVT_DISPLAY_CHANGED, [this](wxDisplayChangedEvent& e) {
        e.Skip();
        CallAfter([this] {
            if (!closing && !IsIconized())
                position(true);
        });
    });
    Bind(wxEVT_CLOSE_WINDOW, [this](wxCloseEvent& e) {
        if (e.CanVeto() && prefs.closeToTray && tray && tray->IsIconInstalled()) {
            capture();
            save();
            Hide();
            e.Veto();
            return;
        }
        quit();
    });
    Bind(wxEVT_ICONIZE, [this](wxIconizeEvent& e) {
        if (e.IsIconized() && prefs.minimizeToTray && tray && tray->IsIconInstalled())
            Hide();
        if (!e.IsIconized())
            CallAfter([this] {
                if (!closing && !IsIconized())
                    position(true);
            });
        e.Skip();
    });
    if (!testing) {
        // Modern Standby only broadcasts desktop suspension to registered windows.
        if (!demo) {
            powerEvents = RegisterSuspendResumeNotification(HWND(GetHandle()), DEVICE_NOTIFY_WINDOW_HANDLE);
            if (!powerEvents)
                debugLog->add("power notification registration failed error=" + std::to_string(GetLastError()));
            else
                debugLog->add("power notifications registered");
        }
        timer.Start(250);
        const bool startMinimized = recovered || (!resume && prefs.startHidden && book->GetSelection() != 3);
        if (!startMinimized || !prefs.minimizeToTray || !tray->IsIconInstalled()) {
            Show();
            if (startMinimized)
                Iconize();
        }
    }
}
void Frame::quit() {
    if (closing)
        return;
    timer.Stop();
    clientWatch.stop();
    monitorApps(true);
    finishTraffic();
    flushDebug();
    if (helpButton)
        ::ShowWindow(helpButton, SW_HIDE);
    cancelSession();
    capture();
    save();
    closing = true;
    if (tray)
        tray->RemoveIcon();
    Destroy();
}
void Frame::simulate(Action a, Device target, bool stop, bool connectAfterLogin) {
    auto& s = state;
    auto& p = profile();
    ip = "192.0.2.42";
    remote = "192.0.2.1";
    s.acceptedStop = 0;
    const bool signingIn = a == Action::Probe;
    if (signingIn)
        a = Action::Login;
    secret.clear();
    nextSecret.clear();
    if (a == Action::Login) {
        p.trusted = "demo";
        p.manualLogout = p.loggedOut = false;
        s = {};
        s.reachable = s.trusted = s.authenticated = s.connected = s.ownerKnown = s.quotaKnown = s.volumeEnabled =
            s.devicesKnown = true;
        s.vessel = "Aurora";
        s.version = "5.06";
        s.email = p.username;
        s.provider = "Starlink";
        s.period = T("Daily", "Сутки").utf8_string();
        s.limit = 1536;
        s.used = 368.25;
        s.remaining = 2541;
        s.nextRenew = 2241;
        s.resetSeconds = 21950;
        s.sessionId = 42;
        s.carrierId = 1;
        s.maxDevices = 2;
        s.devices = {{42, ip, "2026-12-22 09:00", 2541}, {45, "192.0.2.50", "2026-12-22 09:15", 3220}};
        s.carriers = {{1,
                       "Starlink",
                       "",
                       "",
                       1536,
                       368.25,
                       {{"2026-12-22", 368.25}, {"2026-12-21", 1052}, {"2026-12-20", 430}}},
                      {2, "VSAT", "", "", 750, 12, {{"2026-12-22", 12}, {"2026-12-21", 209}}}};
        s.balance = 0;
        s.currency = "USD";
        if (connectAfterLogin || (p.automation.autoConnect && !p.paused) ||
            (!p.username.empty() && demoConnectedUser == p.username)) {
            demoConnectedUser = p.username;
            p.paused = false;
            p.pausedSession = 0;
        } else {
            s.connected = false;
            s.devices.erase(s.devices.begin());
            s.sessionId = 0;
            s.remaining = s.nextRenew = -1;
        }
        if (signingIn)
            book->ChangeSelection(0);
    } else if (a == Action::Renew) {
        s.remaining = 3600;
        s.nextRenew = 3300;
        s.lastRenew = S(now());
    } else if (a == Action::Connect) {
        demoConnectedUser = p.username;
        s.connected = true;
        s.sessionId = 42;
        s.remaining = 3600;
        s.nextRenew = 3300;
        s.devices.push_back({42, ip, "2026-12-22 10:00", 3600});
        p.paused = false;
        p.pausedSession = 0;
    } else if (a == Action::Wallet) {
        tell(T("Demo balance   0 USD", "Демо-баланс   0 USD"));
        return;
    } else if (a == Action::Disconnect || a == Action::DisconnectDevice || (a == Action::Logout && stop)) {
        auto id = a == Action::DisconnectDevice ? target.id : s.sessionId;
        std::erase_if(s.devices, [&](auto& d) { return d.id == id; });
        if (id == s.sessionId) {
            demoConnectedUser.clear();
            s.acceptedStop = id;
            p.pausedSession = s.sessionId;
            s.connected = false;
            s.sessionId = 0;
            s.remaining = s.nextRenew = -1;
            p.paused = true;
        }
    }
    if (a == Action::Logout) {
        s = {};
        book->ChangeSelection(3);
    }
    updated = now();
    record(0, T("Local simulation", "Локальная демонстрация"));
    renderLists();
    refreshView();
}
void Frame::selfTest() {
    auto check = [](bool ok) {
        if (!ok)
            throw std::runtime_error("UI smoke test");
    };
    check(GetTitle() == "Quota Desktop v" QUOTA_VERSION " [DEMO]");
    const auto denied = winError(ERROR_ACCESS_DENIED);
    check(denied == "Win32 5" || denied.StartsWith("Win32 5  Access"));
    check(winError(0xE1234567UL) == "Win32 3777185127");
    {
        // Reproduce a launcher hiding the native window while wxWidgets considers it shown.
        auto hwnd = HWND(GetHandle());
        ShowWithoutActivating();
        ::ShowWindow(hwnd, SW_HIDE);
        check(IsShown() && !::IsWindowVisible(hwnd));
        restore();
        check(::IsWindowVisible(hwnd) && !::IsIconic(hwnd));
        Hide();
    }
    {
        Session sleeping(profile());
        using Notice = Session::Notice;
        Snapshot active, failed, disconnected;
        active.connected = active.ownerKnown = true;
        active.sessionId = 123;
        failed.error = true;
        failed.sessionId = active.sessionId;
        disconnected.ownerKnown = true;
        check(sleeping.connectionNotice(disconnected, active) == Notice::Connected);
        check(sleeping.connectionNotice(active, failed) == Notice::Pending);
        failed.changed = false;
        check(sleeping.connectionNotice(failed, failed) == Notice::None);
        failed.changed = true;
        check(sleeping.connectionNotice(failed, active) == Notice::None);
        check(sleeping.connectionNotice(active, failed) == Notice::Pending);
        check(sleeping.connectionNotice(failed, failed) == Notice::Lost);
        check(sleeping.connectionNotice(failed, failed) == Notice::None);
        check(sleeping.connectionNotice(failed, active) == Notice::Restored);
        check(sleeping.connectionNotice(active, disconnected) == Notice::Lost);
        auto stopped = disconnected;
        stopped.acceptedStop = active.sessionId;
        check(sleeping.connectionNotice(active, stopped) == Notice::None);
        auto delayed = active;
        delayed.acceptedStop = active.sessionId;
        check(sleeping.connectionNotice(active, delayed) == Notice::None);
        check(sleeping.connectionNotice(delayed, disconnected) == Notice::None);
        auto uncertain = failed;
        uncertain.acceptedStop = active.sessionId;
        check(sleeping.connectionNotice(active, uncertain) == Notice::Pending);
        check(sleeping.connectionNotice(uncertain, disconnected) == Notice::None);
        auto newer = active;
        ++newer.sessionId;
        check(sleeping.connectionNotice(active, delayed) == Notice::None);
        check(sleeping.connectionNotice(delayed, newer) == Notice::None);
        check(sleeping.connectionNotice(newer, disconnected) == Notice::Lost);
        check(sleeping.connectionNotice(disconnected, active) == Notice::Connected);
        failed.loggedOut = true;
        check(sleeping.connectionNotice(active, failed) == Notice::Lost);
        check(!sleeping.consumeWake(100));
        check(!sleeping.consumeWake(110));
        check(sleeping.wakePending(3675110));
        check(sleeping.wakePending(std::nullopt));
        check(sleeping.consumeWake(3675110));
        check(!sleeping.consumeWake(3675110));
        sleeping.wake = true;
        check(sleeping.consumeWake(std::nullopt) && !sleeping.wake);
        check(!sleeping.consumeWake(std::nullopt));
        sleeping.wakeLoginPending = true;
        failed.loggedOut = false;
        check(sleeping.connectionNotice(disconnected, failed) == Notice::None);
        check(sleeping.connectionNotice(failed, active) == Notice::WakeRestored);
        check(sleeping.connectionNotice(active, active) == Notice::None);
        sleeping.wakeLoginPending = true;
        auto paused = disconnected;
        paused.paused = true;
        check(sleeping.connectionNotice(active, paused) == Notice::Lost);
        check(sleeping.connectionNotice(paused, active) == Notice::Connected);
        beginSleep();
        check(suspendUntil != Clock::time_point{});
        beginSleep();
        debugLog->add("sleep detail");
        resumeSleep(true);
        resumeSleep(false);
        resumeSleep(true);
        flushDebug();
        auto cycle = logText();
        for (auto label : {ru ? "INFO   Переход в спящий режим" : "INFO   Entering sleep mode",
                           ru ? "INFO   Выход из спящего режима" : "INFO   Resumed from sleep"}) {
            check(cycle.find(label) != std::string::npos && cycle.find(label) == cycle.rfind(label));
        }
        check(cycle.find("sleep detail") == std::string::npos);
        Client offline("127.0.0.1");
        debugLog->request(offline, "POST", "/api/v1/Internet/Login/987654?ipAddress=192.0.2.99", "private-body");
        flushDebug();
        check(!logView->GetValue().Contains("DEBUG"));
        filter->SetStringSelection("DEBUG");
        renderLog();
        auto log = logView->GetValue();
        check(log.Contains("DEBUG") && log.Contains("POST Internet/Login/{id}") && log.Contains("HTTP=0") &&
              !log.Contains("987654") && !log.Contains("192.0.2.99") && !log.Contains("private-body"));
        check(log.size() >= 24 && log[4] == '-' && log[7] == '-' && log[10] == ' ' && log[19] == '.');
        auto start = Clock::now();
        addLog(4, "oldest debug", start);
        for (int i = 0; i < 5000; ++i)
            addLog(4, "debug filler", start + 12h);
        addLog(4, "latest debug", start + 24h);
        showLogPage();
        check(olderLog->IsEnabled() && !logView->GetValue().Contains("oldest debug") &&
              logView->GetValue().Contains("latest debug") && logText().find("oldest debug") != std::string::npos);
        auto browse = [&](wxButton* button) {
            wxCommandEvent event(wxEVT_BUTTON, button->GetId());
            check(button->GetEventHandler()->ProcessEvent(event));
        };
        for (int i = 0; i < 5; ++i)
            browse(olderLog);
        check(!olderLog->IsEnabled() && logView->GetValue().Contains("oldest debug"));
        for (int i = 0; i < 5; ++i)
            browse(newerLog);
        check(!newerLog->IsEnabled() && logView->GetValue().Contains("latest debug"));
        addLog(4, "one second later", start + 24h + 1s);
        check(logRows.size() == 5002 && logText().find("oldest debug") == std::string::npos);
        logRows.clear();
        history.clear();
        filter->SetSelection(6);
        renderLog();
        const auto previousPage = book->GetSelection();
        book->ChangeSelection(4);
        addLog(0, "expired info", Clock::now() - 25h);
        showLogPage();
        check(logView->GetValue().Contains("expired info"));
        debugLog->add("expire ordinary rows");
        flushDebug();
        check(logView->GetValue().empty() && logText().empty());
        book->ChangeSelection(previousPage);
        record(0, "date test");
        auto info = logView->GetValue();
        check(info.size() >= 24 && info[4] == '-' && info[7] == '-' && info[19] == '.' && info.Contains("INFO"));
    }
    check(downloadStatus(0, 2000000, false).StartsWith("0%"));
    check(downloadStatus(999999, 2000000, true).StartsWith("49%"));
    check(downloadStatus(2000000, 2000000, true).Contains(W("Проверка")));
    check(downloadStatus(2000000, 2000000, false).Contains("Verifying"));
    check(quotaCountdown(-1, true) == W("—"));
    check(quotaCountdown(86400, true) == "24:00:00");
    check(quotaCountdown(86401, true) == W("1 дн. 00:00:01"));
    check(quotaCountdown(235 * 3600 + 34 * 60 + 15, true) == W("9 дн. 19:34:15"));
    check(quotaCountdown(172800, false) == "2d 00:00:00");
    {
        struct ResumeHook final : wxModalDialogHook {
            int page = -1;
            int Enter(wxDialog* dialog) override {
                if (auto tabs = wxDynamicCast(dialog->GetChildren().GetFirst()->GetData(), wxNotebook))
                    page = tabs->GetSelection();
                return wxID_CANCEL;
            }
        } hook;
        hook.Register();
        auto saved = prefs;
        saved.resumeVersion = QUOTA_VERSION;
        saved.resumeTab = 4;
        saved.resumeSettings = 2;
        saved.compact = true;
        auto reopened = std::make_unique<Frame>(saved, true, true, true);
        wxYieldIfNeeded();
        check(reopened->book->GetSelection() == 4 && reopened->prefs.compact && hook.page == 2);
        check(reopened->prefs.resumeVersion.empty() && reopened->prefs.resumeSettings == -1);
        hook.page = -1;
        auto normal = std::make_unique<Frame>(saved, true, true);
        wxYieldIfNeeded();
        check(normal->book->GetSelection() != 4 && hook.page == -1);
    }
    for (int lang : {1, 2}) {
        prefs.language = lang;
        build();
        loadProfile();
        position();
        {
            struct ConsentHook final : wxModalDialogHook {
                int answer = wxID_CANCEL;
                wxString message;
                bool cancelDefault = false;
                int Enter(wxDialog* dialog) override {
                    if (auto prompt = dynamic_cast<wxMessageDialog*>(dialog)) {
                        message = prompt->GetMessage();
                        cancelDefault = (prompt->GetMessageDialogStyle() & wxCANCEL_DEFAULT) != 0;
                    }
                    return answer;
                }
            } consent;
            consent.Register();
            check(collectorConsent(this, TaskMode::Install, true)==wxID_CANCEL);
            check(consent.cancelDefault && consent.message.Contains("QuotaCollector.exe") && consent.message.Contains("Program Files"));
            consent.answer = wxID_NO;
            check(collectorConsent(this, TaskMode::Install, true)==wxID_NO);
            consent.answer = wxID_YES;
            check(collectorConsent(this, TaskMode::Install, true)==wxID_OK);
            consent.answer = wxID_CANCEL;
            for (auto action : {TaskMode::Update,TaskMode::Enable,TaskMode::Disable,TaskMode::Remove})
                check(collectorConsent(this,action)==wxID_CANCEL && consent.cancelDefault);
            consent.answer = wxID_OK;
            check(!collectorResult(this,ERROR_CANCELLED,true) && consent.message.Contains(T("cancelled","отменён")));
            check(!history.empty() && history.back().level == 0);
            check(!collectorResult(this,ERROR_ACCESS_DENIED,true) && history.back().level == 3);
            check(collectorResult(this,ERROR_SUCCESS,true) && history.back().level == 1 &&
                  history.back().line.find(S(T("Traffic collector updated", "Сборщик трафика обновлён"))) != std::string::npos);
        }
        {
            struct MonitorHook final : wxModalDialogHook {
                bool valid = false;
                int Enter(wxDialog* dialog) override {
                    auto tabs = wxDynamicCast(dialog->GetChildren().GetFirst()->GetData(), wxNotebook);
                    if (!tabs || tabs->GetPageCount() != 3)
                        return wxID_CANCEL;
                    int checks = 0;
                    for (int i : {1, 2}) {
                        tabs->SetSelection(i);
                        for (auto control : tabs->GetPage(i)->GetChildren())
                            if (auto box = wxDynamicCast(control, wxCheckBox); box && !box->GetValue())
                                ++checks;
                    }
                    valid = checks == 2;
                    return wxID_CANCEL;
                }
            } monitor;
            monitor.Register();
            monitorDialog();
            check(monitor.valid);
        }
        {
            struct CancelEdit final : wxModalDialogHook {
                int fields = 0;
                int Enter(wxDialog* dialog) override {
                    auto tabs = wxDynamicCast(dialog->GetChildren().GetFirst()->GetData(), wxNotebook);
                    if (tabs)
                        for (auto child : tabs->GetPage(0)->GetChildren()) {
                            if (auto text = wxDynamicCast(child, wxTextCtrl)) {
                                ++fields;
                                text->SetValue("discard");
                            }
                            if (auto box = wxDynamicCast(child, wxCheckBox))
                                box->SetValue(false);
                        }
                    return wxID_CANCEL;
                }
            } cancel;
            cancel.Register();
            const auto original = profile();
            check(!profileDialog(ProfileAction::Edit));
            cancel.Unregister();
            check(cancel.fields == 4 && profile().server == original.server && profile().username == original.username &&
                  profile().encrypted == original.encrypted && profile().remember == original.remember);
            struct EditorHook final : wxModalDialogHook {
                int step = 0;
                bool sleepChecked = false;
                int Enter(wxDialog* dialog) override {
                    auto tabs = wxDynamicCast(dialog->GetChildren().GetFirst()->GetData(), wxNotebook);
                    if (!tabs || tabs->GetPageCount() != (step == 2 ? 3u : 4u))
                        return wxID_CANCEL;
                    if (step == 2) {
                        for (auto child : tabs->GetPage(0)->GetChildren())
                            if (auto box = wxDynamicCast(child, wxCheckBox); box &&
                                (box->GetLabel() == "Disconnect when entering sleep mode" ||
                                 box->GetLabel() == W("Отключаться при переходе в спящий режим")))
                                sleepChecked = box->GetValue();
                        for (auto child : tabs->GetPage(0)->GetChildren())
                            if (auto action = wxDynamicCast(child, wxButton); action && action->IsShown() &&
                                !action->IsEnabled() && (action->GetLabel() == "Check now" ||
                                                         action->GetLabel() == W("Проверить сейчас")))
                                ++step; // No network checks in demo mode.
                        return wxID_CANCEL;
                    }
                    for (auto child : tabs->GetPage(3)->GetChildren())
                        if (auto box = wxDynamicCast(child, wxCheckBox)) {
                            box->SetValue(!box->GetValue());
                            break;
                        }
                    int checks = 0;
                    for (auto child : tabs->GetPage(2)->GetChildren())
                        if (auto box = wxDynamicCast(child, wxCheckBox)) {
                            ++checks;
                            box->SetValue(!box->GetValue());
                        }
                    if (checks != 4)
                        return wxID_CANCEL;
                    int field = 0;
                    for (auto child : tabs->GetPage(0)->GetChildren())
                        if (auto text = wxDynamicCast(child, wxTextCtrl)) {
                            if (++field == 1)
                                text->ChangeValue(step ? "LAN Copy" : "Renamed");
                            else if (step && field == 2)
                                text->ChangeValue("192.0.2.1");
                        }
                    if (step)
                        for (auto child : tabs->GetPage(1)->GetChildren())
                            if (auto choice = wxDynamicCast(child, wxChoice)) {
                                choice->SetSelection(2);
                                wxCommandEvent changed(wxEVT_CHOICE, choice->GetId());
                                choice->GetEventHandler()->ProcessEvent(changed);
                                break;
                            }
                    ++step;
                    return wxID_OK;
                }
            } hook;
            hook.Register();
            const auto saved = prefs;
            auto currentSession = session;
            check(!profileSummary->IsEditable() && profileSummary->GetValue().Contains(W(profile().server)) &&
                  profileSummary->GetValue().Contains(W(profile().username)));
            prefs.disconnectOnSleep = true;
            book->SetSelection(3);
            check(profileDialog(ProfileAction::Edit) && book->GetSelection() == 3);
            check(prefs.disconnectOnSleep);
            check(profile().name == "Renamed" && session == currentSession && profile().trusted == "demo");
            check(profile().automation == Automation{false, true, false, false} && profile().flags.afterServer);
            profile().draft = {true, profile().server, "draft@example.org", protect("temporary-test")};
            bindProfileFields();
            book->SetSelection(0);
            book->SetSelection(3);
            check(dirty && unprotect(profile().draft.protectedPassword) == "temporary-test");
            const auto path = std::filesystem::temp_directory_path() /
                              ("quota-draft-test-" + std::to_string(GetCurrentProcessId()) + ".json");
            saveSettings(prefs, path);
            prefs = loadSettings(path);
            std::filesystem::remove(path);
            loadProfile();
            check(dirty && profile().draft.username == "draft@example.org" && unprotect(profile().draft.protectedPassword) == "temporary-test");
            check(profileDialog(ProfileAction::Copy) && book->GetSelection() == 3);
            check(!state.authenticated && !state.connected);
            check(profile().name == "LAN Copy" && profile().adapter == "lan" && profile().trusted.empty() &&
                  prefs.profiles.size() == 2 && prefs.profiles.front().name == "Renamed");
            check(profile().server == "192.0.2.1" && profile().encrypted == "mock" &&
                  profile().network.empty());
            check(!dirty && !profile().draft.active && profile().username != "draft@example.org");
            check(!profile().flags.afterServer && prefs.profiles.front().flags.afterServer);
            check(prefs.disconnectOnSleep);
            check(profile().automation == Automation{} &&
                  prefs.profiles.front().automation == Automation{false, true, false, false});
            auto selectProfile = [&](int index) {
                profiles->SetSelection(index);
                wxCommandEvent changed(wxEVT_CHOICE, profiles->GetId());
                profiles->GetEventHandler()->ProcessEvent(changed);
            };
            profile().remember = false;
            profile().draft = {true, "other.invalid", "other", protect("other-test")};
            book->SetSelection(3);
            selectProfile(0);
            check(book->GetSelection() == 3);
            check(dirty && profile().draft.username == "draft@example.org" &&
                  profile().username == saved.profiles.front().username && profile().encrypted == "mock");
            selectProfile(1);
            check(!profile().remember && profile().draft.server == "other.invalid" &&
                  unprotect(profile().draft.protectedPassword) == "other-test");
            build();
            bindProfileFields();
            check(dirty && profile().draft.username == "other");
            prefsDialog();
            check(hook.step == 3 && hook.sleepChecked);
            check(profile().draft.active && profile().draft.username == "other");
            book->SetSelection(3);
            check(profileDialog(ProfileAction::Edit) && profile().username == "other" &&
                  book->GetSelection() == 3);
            check(!state.connected);
            prefs = saved;
            loadProfile();
        }
        {
            struct DeleteHook final : wxModalDialogHook {
                bool disconnect = false, checked = false, warned = false;
                int Enter(wxDialog* dialog) override {
                    for (auto child : dialog->GetChildren())
                        if (auto text = wxDynamicCast(child, wxStaticText)) {
                            warned = text->GetLabel().Contains("local profile") ||
                                     text->GetLabel().Contains(W("локальный профиль"));
                        } else if (auto box = wxDynamicCast(child, wxCheckBox)) {
                            checked = box->GetValue() && dialog->GetDefaultItem() &&
                                      dialog->GetDefaultItem()->GetId() == wxID_CANCEL;
                            box->SetValue(disconnect);
                            return wxID_OK;
                        }
                    return wxID_CANCEL;
                }
            } hook;
            hook.Register();
            const auto saved = prefs;
            state.ownerKnown = false;
            deleteProfile();
            check(hook.warned && prefs.profiles.size() == saved.profiles.size() && state.connected);
            for (bool disconnectFirst : {false, true}) {
                prefs.profiles.push_back(profile());
                prefs.active = 1;
                book->SetSelection(3);
                loadProfile();
                check(own() && state.connected);
                hook.disconnect = disconnectFirst;
                hook.checked = false;
                deleteProfile();
                check(hook.checked && prefs.profiles.size() == 1 && prefs.active == 0 &&
                      state.connected == !disconnectFirst && book->GetSelection() == 3);
            }
            ProfileRemoval pendingRemoval{0, Device{42, ip}};
            state.acceptedStop = 42;
            check(pendingRemoval.confirmed(0, ip, state) && !pendingRemoval.confirmed(1, ip, state) &&
                  !pendingRemoval.confirmed(0, "192.0.2.99", state));
            state.error = true;
            check(!pendingRemoval.confirmed(0, ip, state));
            state.error = false;
            state.ownerKnown = false;
            check(!pendingRemoval.confirmed(0, ip, state));
            prefs = saved;
            demoConnectedUser = profile().username;
            loadProfile();
        }
        {
            struct CheckNowHook final : wxModalDialogHook {
                bool stayedOpen = false;
                int Enter(wxDialog* dialog) override {
                    auto tabs = wxDynamicCast(dialog->GetChildren().GetFirst()->GetData(), wxNotebook);
                    if (!tabs)
                        return wxID_CANCEL;
                    for (auto child : tabs->GetPage(0)->GetChildren()) {
                        auto action = wxDynamicCast(child, wxButton);
                        if (!action || !action->IsShown() || !action->IsEnabled() ||
                            (action->GetLabel() != "Check now" && action->GetLabel() != W("Проверить сейчас")))
                            continue;
                        dialog->CallAfter([this, action, dialog] {
                            wxCommandEvent click(wxEVT_BUTTON, action->GetId());
                            click.SetEventObject(action);
                            action->GetEventHandler()->ProcessEvent(click);
                            stayedOpen = dialog->IsModal();
                            if (stayedOpen)
                                dialog->EndModal(wxID_CANCEL);
                        });
                        return wxID_NONE;
                    }
                    return wxID_CANCEL;
                }
            } hook;
            hook.Register();
            auto options = prefs;
            options.frequency = 0;
            options.hideUpdateDialog = true;
            SettingsUpdates controls;
            bool clicked = false;
            controls.check = [&](bool start) {
                clicked = start;
                return W("Up to date");
            };
            check(!editOptions(this, options, ru, controls, 0) && clicked && hook.stayedOpen);
            int offers = 0;
            controls.offer = [&](wxWindow* parent, const UpdateInfo& info, int page, bool unsaved) {
                if (parent->IsShown() && info.version == "9.0.0.1" && page == 0 && !unsaved)
                    ++offers;
                return false; // Later
            };
            controls.check = [&](bool) {
                controls.available.emplace().version = "9.0.0.1";
                return W("Available  v9.0.0.1");
            };
            hook.stayedOpen = false;
            check(!editOptions(this, options, ru, controls, 0) && offers == 1 && hook.stayedOpen);
            check(options.frequency == 0 && options.hideUpdateDialog);
        }
        // Opening Usage while another request is running must queue a single refresh.
        book->SetSelection(0);
        pending = Action::Tick;
        std::promise<Result> inFlight;
        job = inFlight.get_future();
        book->SetSelection(2);
        check(usagePending && !dispatchUsage());
        book->SetSelection(1);
        check(!usagePending);
        book->SetSelection(2);
        inFlight.set_value(Result{});
        job.get();
        check(dispatchUsage() && !usagePending && !dispatchUsage());
        auto selectedRow = [&] { return totals->GetNextItem(-1, wxLIST_NEXT_ALL, wxLIST_STATE_SELECTED); };
        check(selectedRow() == 0 && !selectedCarrier && days->GetItemCount() == 3);
        totals->SetItemState(1, wxLIST_STATE_SELECTED, wxLIST_STATE_SELECTED);
        check(selectedCarrier == 2 && days->GetItemCount() == 2 && dailyTitle->GetLabel().Contains("VSAT"));
        renderLists();
        check(selectedRow() == 1 && days->GetItemCount() == 2);
        book->SetSelection(1);
        book->SetSelection(2);
        check(selectedRow() == 0 && !selectedCarrier && days->GetItemCount() == 3 &&
              dailyTitle->GetLabel().Contains("Starlink"));
        book->SetSelection(0);
        state.carrierId = 2;
        book->SetSelection(2);
        check(selectedRow() == 1 && !selectedCarrier && days->GetItemCount() == 2);
        state.carriers[1].dailyStatus = DailyStatus::Empty;
        state.carriers[1].days.clear();
        renderLists();
        check(selectedRow() == 1 && !dailyNote->GetLabel().empty());
        state.carrierId = 1;
        renderLists();
        book->SetSelection(0);
        auto old = session;
        Result stale;
        stale.source = std::make_shared<Session>(profile());
        stale.snap.loggedOut = true;
        stale.snap.authenticated = false;
        apply(std::move(stale));
        check(session == old && state.authenticated && !profile().loggedOut);
        if (wxGetenv("QUOTA_UI_CAPTURE")) {
            if (lang == 1)
                wxInitAllImageHandlers();
            auto capturePage = [&](const char* file, bool repaint = true) {
                if (repaint) {
                    Layout();
                    root->Layout();
                    RedrawWindow(HWND(GetHandle()), nullptr, nullptr,
                                 RDW_INVALIDATE | RDW_ERASE | RDW_FRAME | RDW_ALLCHILDREN | RDW_UPDATENOW);
                }
                wxYieldIfNeeded();
                wxMilliSleep(220);
                wxBitmap bitmap(GetSize());
                wxMemoryDC dc(bitmap);
                check(PrintWindow(HWND(GetHandle()), HDC(dc.GetHDC()), PW_RENDERFULLCONTENT) != FALSE);
                dc.SelectObject(wxNullBitmap);
                RECT window{}, frame{};
                const auto hwnd = HWND(GetHandle());
                check(GetWindowRect(hwnd, &window) &&
                      SUCCEEDED(DwmGetWindowAttribute(hwnd, DWMWA_EXTENDED_FRAME_BOUNDS, &frame, sizeof(frame))));
                // The compositor's side and bottom borders are black placeholders
                // in PrintWindow. Keep the caption and the exact client width.
                POINT origin{};
                RECT client{};
                check(::ClientToScreen(hwnd, &origin) && ::GetClientRect(hwnd, &client));
                const wxRect visible(origin.x - window.left, frame.top - window.top,
                                     client.right, origin.y + client.bottom - frame.top);
                check(wxRect(GetSize()).Contains(visible) && !visible.IsEmpty());
                // PrintWindow returns the rectangular backing surface before DWM clips
                // the Windows 11 frame. Supply the corner coverage in the PNG alpha.
                auto shot = bitmap.GetSubBitmap(visible).ConvertToImage();
                if (shot.HasAlpha())
                    shot.ClearAlpha();
                shot.InitAlpha();
                const int radius = FromDIP(8);
                for (int y = 0; y < radius; ++y) {
                    for (int x = 0; x < radius; ++x) {
                        const double distance = std::hypot(radius - x - 0.5, radius - y - 0.5);
                        const auto alpha = static_cast<unsigned char>(
                            std::lround(255 * std::clamp(radius + 0.5 - distance, 0., 1.)));
                        for (int col : {x, shot.GetWidth() - 1 - x})
                            for (int row : {y, shot.GetHeight() - 1 - y})
                                shot.SetAlpha(col, row, alpha);
                    }
                }
                check(shot.SaveFile(W(file) + (lang == 1 ? "-en.png" : "-ru.png"), wxBITMAP_TYPE_PNG));
            };
            const auto originalName = profile().name;
            profile().name = "Aurora Charter @Bridge";
            refreshView();
            CentreOnScreen();
            ShowWithoutActivating();
            capturePage("internet");
            book->ChangeSelection(1);
            capturePage("devices");
            book->ChangeSelection(2);
            capturePage("usage");
            book->ChangeSelection(3);
            capturePage("more");
            Hide();
            toggle();
            CentreOnScreen();
            ShowWithoutActivating();
            capturePage("compact");
            profile().name = originalName;
            refreshView();
            prefs.availableVersion = "1.1.0.1";
            showUpdateStatus();
            position(true);
            capturePage("update-panel");
            toggle();
            capturePage("update-full", false);
            toggle();
            prefs.availableVersion.clear();
            showUpdateStatus();
            Hide();
            toggle();
        }
        layoutTests();
        check(!updatePanel->IsShown() && !IsNewerVersion(QUOTA_VERSION, QUOTA_VERSION));
        check(!IsNewerVersion("invalid", QUOTA_VERSION));
        prefs.hideUpdateDialog = true;
        auto finishCheck = [&](std::optional<UpdateInfo> info) {
            std::promise<std::optional<UpdateInfo>> result;
            checking = result.get_future();
            result.set_value(std::move(info));
            updatePoll();
            check(!checking.valid());
        };
        UpdateInfo available;
        available.version = "9.0.0.1";
        finishCheck(available);
        check(updatePanel->IsShown() && updateLabel->GetLabel().Contains("9.0.0.1"));
        layoutTests();
        {
            struct OfferHook final : wxModalDialogHook {
                bool seen = false;
                int Enter(wxDialog* dialog) override {
                    for (auto child : dialog->GetChildren())
                        if (auto box = wxDynamicCast(child, wxCheckBox)) {
                            seen = box->GetValue();
                            box->SetValue(false);
                        }
                    return wxID_NO;
                }
            } offer;
            offer.Register();
            const auto frequency = prefs.frequency;
            prefs.frequency = 0;
            manualCheck = true;
            const auto saved = state;
            state.connected = state.ownerKnown = state.trusted = state.reachable = state.authenticated = true;
            state.quotaBlocked = state.quotaKnown = state.foreign = false;
            state.nextRenew = -1;
            check(downloadGate() == DownloadGate::ConfirmTraffic);
            finishCheck(available);
            state.quotaBlocked = true;
            check(downloadGate() == DownloadGate::Limit);
            state.quotaBlocked = state.ownerKnown = false;
            check(downloadGate() == DownloadGate::Owner);
            state.ownerKnown = state.quotaKnown = true;
            state.nextRenew = 119;
            check(downloadGate() == DownloadGate::Renewal);
            state.nextRenew = 120;
            check(downloadGate() == DownloadGate::Allow);
            state.connected = false;
            state.foreign = true;
            check(downloadGate() == DownloadGate::Owner);
            state.foreign = state.ownerKnown = false;
            check(downloadGate() == DownloadGate::Owner);
            state = saved;
            refreshView();
            check(offer.seen && !prefs.hideUpdateDialog && updatePanel->IsShown());
            manualCheck = false;
            prefs.frequency = frequency;
        }
        finishCheck(std::nullopt);
        check(!updatePanel->IsShown() && prefs.availableVersion.empty());
        prefs.hideUpdateDialog = false;
        check(book->GetPageCount() == 5 && devices->GetItemCount() == 2 && days->GetItemCount() == 3);
        const auto key = trafficAccountKey();
        check(!key.empty() && key.find(profile().username) == std::string::npos);
        peerMacs["192.0.2.50"] = "02:00:11:22:33:44";
        prefs.whitelists[key] = {{ip, "Local"}, {"192.0.2.50", "Bridge PC"}};
        renderLists();
        check(devices->GetItemText(0) == T("This PC", "Этот ПК") && devices->GetItemText(1) == "Bridge PC");
        prefs.whitelists.clear();
        renderLists();
        check(devices->GetItemText(1) == T("Device", "Устройство"));
        check(devices->GetItemText(1, 2) == "02:00:11:22:33:44");
        peerMacs.clear();
        renderLists();
        check(devices->GetItemText(1, 2) == W("—"));
        const auto quotaTip = wxString::Format("%.2f MB / %.2f MB", state.limit - state.used, state.limit);
        check(gauge->GetToolTipText() == quotaTip && smallGauge->GetToolTipText() == quotaTip);
        check(gauge->HasFlag(wxFULL_REPAINT_ON_RESIZE) && smallGauge->HasFlag(wxFULL_REPAINT_ON_RESIZE));
        check(sizeText(1536, 2) == wxString::Format("%.2f GB", 1.536));
        check(sizeText(1536) == wxString::Format("%.3f GB", 1.536));
        for (size_t i = 0; i < 5; i++) {
            book->ChangeSelection(i);
            book->GetPage(i)->Layout();
            if (i == 2)
                check(totals->GetSize().y > days->GetSize().y && days->GetCountPerPage() >= 3);
        }
        toggle();
        check(mini->IsShown() && !book->IsShown());
        toggle();
        run(Action::Renew);
        check(state.remaining == 3600);
        run(Action::Disconnect);
        check(!state.connected && profile().paused);
        check(!loginButton->IsEnabled() && logout->IsEnabled());
        run(Action::Connect);
        check(state.connected && state.devices.size() == 2);
        check(!loginButton->IsEnabled() && logout->IsEnabled());
        state.foreign = true;
        refreshView();
        check(!disconnect->IsEnabled() && !renew->IsEnabled() && !connect->IsEnabled());
        state.foreign = false;
        state.quotaBlocked = true;
        refreshView();
        check(!renew->IsEnabled());
        auto expected = Device{state.sessionId, ip};
        session = std::make_shared<Session>(profile());
        profile().paused = true;
        profile().pausedSession = state.sessionId - 1;
        pending = Action::Tick;
        Result browser;
        browser.source = session;
        browser.snap = state;
        browser.snap.paused = false;
        browser.snap.changed = true;
        apply(std::move(browser));
        check(!profile().paused && !profile().pausedSession);
        state.foreign = true;
        pending = Action::Tick;
        job = std::async(std::launch::async, [ctx = session] {
            Result delayed;
            delayed.source = ctx;
            delayed.snap.authenticated = true;
            delayed.snap.loggedOut = false;
            return delayed;
        });
        confirmLogout(expected, true, true);
        check(session->cancelled && logoutIntent && logoutIntent->id == 0);
        check(!loginButton->IsEnabled() && !logout->IsEnabled());
        apply(job.get());
        dispatchLogout();
        check(!logoutIntent && !state.authenticated && profile().manualLogout && profile().paused &&
              profile().encrypted.empty());
        check(!profile().loggedOut && profile().loginBlocked());
        check(loginButton->IsEnabled() && !logout->IsEnabled());
        check(connect->IsEnabled() && quick->IsEnabled());
        run(Action::Connect);
        check(state.authenticated && state.connected && !connect->IsEnabled());
        state = {};
        profile().manualLogout = false;
        session = std::make_shared<Session>(profile());
        pending = Action::Login;
        auto failedLogin = [&](bool rejected) {
            Result failure;
            failure.source = session;
            failure.snap.error = true;
            failure.snap.loggedOut = rejected;
            apply(std::move(failure));
        };
        failedLogin(false); // A network failure is not a credential rejection.
        check(!profile().loginBlocked());
        check(loginButton->IsEnabled() && !logout->IsEnabled());
        failedLogin(true);
        check(profile().loggedOut);
        failedLogin(false);
        check(profile().loggedOut);
        profile().loggedOut = false;
        profile().encrypted = "mock";
    }
}
#ifndef QUOTA_GUI_UPGRADE_TEST
class App final : public wxApp {
    std::unique_ptr<wxSingleInstanceChecker> instance;
    std::optional<int> code;

public:
    bool OnInit() override {
        std::vector<std::wstring> args;
        for (int i = 0; i < argc; i++)
            args.emplace_back(argv[i]);
        if (argc == 4 && args[1] == L"--watch-client") {
            code = WatchClient(args);
            return true;
        }
        const bool recovered = argc == 2 && args[1] == L"--recover-client";
        if (argc == 4 && args[1] == L"--collector-task") {
            code = manageCollectorTask(args[2], args[3]);
            return true;
        }
        if (argc == 3 && args[1] == L"--app-trace-helper") {
            code = runAppTraceHelper(args[2]);
            return true;
        }
        if ((code = RunUpdateMode(args)))
            return true;
        // Explicit diagnostics only. Do not open a profile or start the installer.
        if (argc == 2 && args[1] == L"--verify-update") {
            wxLogNull quiet;
            try {
                auto update = CheckForUpdate(QUOTA_VERSION);
                if (update) {
                    auto staged = PrepareUpdate(*update);
                    code = staged ? 0 : 1;
                } else
                    code = 3;
            } catch (...) {
                code = 1;
            }
            return true;
        }
        const bool test = argc == 2 && args[1] == L"--self-test";
        const bool demo = test || (argc == 2 && (args[1] == L"--demo" || args[1] == L"--demo-en" ||
                                                 args[1] == L"--demo-ru"));
        if (!demo && !recovered && argc > 1 && args[1] != L"--quota-update-cleanup") {
            code = 2;
            return true;
        }
        if (!test) {
            instance = std::make_unique<wxSingleInstanceChecker>((demo ? "QuotaDesktopDemo-" : "QuotaDesktop-") +
                                                                 wxGetUserId());
            if (instance->IsAnotherRunning()) {
                if (!recovered && EnumWindows(activateInstance, demo))
                    if (auto h = FindWindowW(nullptr, demo ? L"Quota Desktop [DEMO]" : L"Quota Desktop"))
                        PostMessageW(h, WM_APP + 74, 0, 0);
                code = 0;
                return true;
            }
        }
        try {
            Preferences p;
            if (!demo)
                p = loadSettings(configPath());
            else {
                p.current().username = "demo@example.org";
                p.current().name = "Demo";
                p.current().trusted = "demo";
                p.current().encrypted = "mock";
                if (!test) {
                    p.language = args[1] == L"--demo-ru" ? 2 : args[1] == L"--demo-en" ? 1 : 0;
                    p.trafficLog = p.notifyDevices = p.appLog = true;
                    p.current().verifiedAccountKey = std::string(64, 'a');
                    p.current().network = "demo|192.0.2.1|{11111111-1111-1111-1111-111111111111}|Aurora";
                    p.appRules = "*@dualog.pc\nmail.exe@office.example.org|accounts=" +
                                 p.current().verifiedAccountKey +
                                 "|network={11111111-1111-1111-1111-111111111111}";
                }
            }
            if (test) {
                wxLogNull quiet;
                settingsTests();
                RunUpdateSelfTests();
                auto f = new Frame(std::move(p), true, true);
                f->selfTest();
                delete f;
                code = 0;
            } else {
                const bool updated = argc == 4 && args[1] == L"--quota-update-cleanup";
                SetTopWindow(new Frame(std::move(p), demo, false, updated, recovered));
                // Don't let close-to-tray veto Windows shutdown or stop logging on a cancelled query.
                Bind(wxEVT_QUERY_END_SESSION, [](wxCloseEvent&) {});
                Bind(wxEVT_END_SESSION, [this](wxCloseEvent& event) {
                    if (auto* window = GetTopWindow())
                        window->Close(true);
                    event.Skip();
                });
            }
        } catch (...) {
            if (!test)
                wxMessageBox("Could not load Quota Desktop. Check %LOCALAPPDATA%\\QuotaDesktop\\settings.json.",
                             "Quota Desktop", wxOK | wxICON_ERROR);
            code = 1;
        }
        return true;
    }
    int OnRun() override {
        if (code)
            return *code;
        return wxApp::OnRun();
    }
};
#endif
} // namespace quota
#ifndef QUOTA_GUI_UPGRADE_TEST
wxIMPLEMENT_APP(quota::App);
#endif
