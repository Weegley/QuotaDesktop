#include "ui.h"
#include <wx/filedlg.h>
#include <wx/hyperlink.h>
#include <wx/statline.h>
namespace quota {
namespace {
wxString checkFailure(bool ru) {
    try {
        throw;
    } catch (const std::exception& error) {
        return W(UpdateErrorMessage(error, ru));
    } catch (...) {
        return W(ru ? "Сервис обновлений недоступен" : "Update service unavailable");
    }
}
} // namespace
void Frame::eraseProfile() {
    prefs.profiles.erase(prefs.profiles.begin() + prefs.active);
    if (prefs.profiles.empty())
        prefs.profiles.emplace_back();
    prefs.active = 0;
    loadProfile();
}
void Frame::deleteProfile() {
    if (!ready())
        return;
    const auto index = prefs.active;
    const auto source = session;
    const Device expected{state.sessionId, ip};
    const auto canDisconnect = [&] { return own() && state.connected && state.sessionId && !ip.empty(); };
    const bool active = canDisconnect();
    const bool localOnly = !active && (state.connected || state.sessionId);
    wxDialog d(this, wxID_ANY, T("Delete profile", "Удаление профиля"));
    auto z = new wxBoxSizer(wxVERTICAL);
    d.SetSizer(z);
    auto title = new wxStaticText(&d, wxID_ANY, "");
    auto question = T("Delete profile ", "Удалить профиль ") + W(profile().name) + "?";
    if (localOnly)
        question += T("\n\nOnly the local profile will be removed. This PC may stay connected because "
                      "session ownership could not be verified.",
                      "\n\nБудет удалён только локальный профиль. Владелец сессии не подтверждён, "
                      "поэтому интернет на этом ПК может остаться подключённым.");
    title->SetLabelText(question);
    title->Wrap(FromDIP(380));
    z->Add(title, 0, wxALL, FromDIP(12));
    wxCheckBox* stop = nullptr;
    if (active) {
        stop = new wxCheckBox(&d, wxID_ANY, T("Disconnect this PC", "Отключить интернет на этом ПК"));
        stop->SetValue(true);
        z->Add(stop, 0, wxLEFT | wxRIGHT, FromDIP(12));
    }
    auto buttons = new wxStdDialogButtonSizer();
    auto cancel = new wxButton(&d, wxID_CANCEL, T("Cancel", "Отмена"));
    buttons->AddButton(new wxButton(&d, wxID_OK, T("Delete", "Удалить")));
    buttons->AddButton(cancel);
    buttons->Realize();
    z->Add(buttons, 0, wxALIGN_CENTER | wxALL, FromDIP(12));
    d.Fit();
    d.CentreOnParent();
    cancel->SetDefault();
    cancel->SetFocus();
    if (d.ShowModal() != wxID_OK || !ready() || prefs.active != index || source != session)
        return;
    if (!profile().meterOriginal.adapter.empty() &&
        !ask(T("Delete the saved original network cost too? Windows settings will stay as they are.",
               "Удалить и сохранённый исходный режим сети? Настройка Windows останется без изменений.")))
        return;
    if (!ready() || index != prefs.active || source != session)
        return;
    if (active != canDisconnect() || expected.id != state.sessionId ||
        (!active && localOnly != bool(state.connected || state.sessionId)) || (active && expected.ip != ip)) {
        tell(T("Connection changed. Review the profile and try again.",
               "Подключение изменилось. Проверьте профиль и повторите попытку."));
        return;
    }
    if (stop && stop->GetValue())
        run(Action::Disconnect, expected, true, FollowUp::DeleteProfile);
    else
        eraseProfile();
}
void Frame::signOut() {
    if (!ready() || !state.authenticated)
        return;
    wxDialog d(this, wxID_ANY, T("Sign out", "Выход из аккаунта"));
    auto z = new wxBoxSizer(wxVERTICAL);
    d.SetSizer(z);
    Device expected{state.sessionId, ip};
    auto stop =
        check(&d, row(z), T("Disconnect this PC", "Отключить интернет на этом ПК"), own() && state.connected);
    stop->Enable(own() && state.connected);
    auto forget = check(&d, row(z), T("Delete saved password", "Удалить сохранённый пароль"), false);
    z->Add(d.CreateButtonSizer(wxOK | wxCANCEL), 0, wxALIGN_CENTER | wxALL, 12);
    d.Fit();
    if (d.ShowModal() == wxID_OK)
        confirmLogout(expected, stop->GetValue(), forget->GetValue());
}
void Frame::confirmLogout(Device expected, bool stop, bool forget) {
    cancelHistory(true);
    usagePending = false;
    selectedCarrier = 0;
    checkingProfile = -1;
    startupCheck = false;
    // Stop automatic sign-in for this run, even if a poll is in flight.
    // Only credential and trust failures should block sign-in after restart.
    auto& p = profile();
    p.manualLogout = p.paused = true;
    if (forget) {
        p.encrypted.clear();
        p.draft.protectedPassword.clear();
    }
    secret.clear();
    nextSecret.clear();
    save();
    bool same =
        stop && expected.id && own() && state.connected && expected.id == state.sessionId && expected.ip == ip;
    logoutIntent = same ? expected : Device{};
    if (job.valid() && session)
        session->cancelled = true;
    state = {};
    state.loggedOut = state.paused = true;
    trafficInterrupted = true;
    trafficAdapter.clear();
    trafficUpdate();
    renderLists();
    refreshView();
    dispatchLogout();
}
void Frame::dispatchLogout() {
    if (!logoutIntent || job.valid() || closing)
        return;
    auto expected = *logoutIntent;
    logoutIntent.reset();
    if (session)
        session->cancelled = false;
    run(Action::Logout, expected, expected.id != 0);
}
void Frame::password() {
    if (!ready() || !state.trusted)
        return;
    if (dirty && (profile().draft.server != profile().server || profile().draft.username != profile().username)) {
        tell(T("Sign in to the edited account before changing its password.",
               "Перед сменой пароля войдите в указанный аккаунт."));
        return;
    }
    wxDialog d(this, wxID_ANY, T("Change password", "Смена пароля"));
    auto z = new wxBoxSizer(wxVERTICAL);
    d.SetSizer(z);
    auto input = [&](wxString text) {
        z->Add(new wxStaticText(&d, wxID_ANY, text), 0, wxLEFT | wxTOP, 10);
        auto w = new wxTextCtrl(&d, wxID_ANY, "", wxDefaultPosition, FromDIP(wxSize(305, -1)), wxTE_PASSWORD);
        z->Add(w, 0, wxALL | wxEXPAND, 10);
        return w;
    };
    auto old = input(T("Current password", "Старый пароль")),
         next = input(T("New password (8+ characters)", "Новый пароль (от 8 символов)")),
         again = input(T("Confirm password", "Подтвердите пароль"));
    z->Add(d.CreateButtonSizer(wxOK | wxCANCEL), 0, wxALIGN_RIGHT | wxALL, 10);
    d.Fit();
    while (d.ShowModal() == wxID_OK) {
        if (!ready())
            return;
        if (old->IsEmpty() || next->GetValue().length() < 8 || next->GetValue() != again->GetValue()) {
            tell(T("Check all three fields", "Проверьте все три поля"));
            continue;
        }
        secret = S(old->GetValue());
        nextSecret = S(next->GetValue());
        run(Action::ChangePassword);
        return;
    }
}
void Frame::disconnectDevice() {
    if (!ready())
        return;
    long n = devices->GetNextItem(-1, wxLIST_NEXT_ALL, wxLIST_STATE_SELECTED);
    if (n < 0 || size_t(n) >= state.devices.size()) {
        tell(T("Select a device", "Выберите устройство"));
        return;
    }
    auto d = state.devices[n];
    if (d.ip.find(':') != std::string::npos) {
        tell(T("This server connection only supports disconnecting IPv4 addresses.",
               "Через это подключение можно отключать только устройства с IPv4-адресом."));
        return;
    }
    if (d.ip == ip && (!own() || d.id != state.sessionId))
        return;
    if (ask(T("Disconnect device ", "Отключить устройство ") + W(d.ip) + "?"))
        run(Action::DisconnectDevice, d);
}
void Frame::reopenSettings() {
    if (pendingSettings < 0 || startupCheck || busy() || !IsEnabled() || offerOpen)
        return;
    const int page = pendingSettings;
    pendingSettings = -1;
    prefsDialog(page);
}
void Frame::prefsDialog(int page) {
    if (!ready())
        return;
    auto next = prefs;
    SettingsUpdates controls;
    if (!demo)
        controls.collectorSettings = [this](wxWindow* parent) { collectorSettings(parent); };
    controls.accountKey = trafficAccountKey();
    if (state.authenticated && state.ownerKnown && state.devicesKnown)
        controls.devices = state.devices;
    if (!demo && !downloading.valid() && !offerOpen) {
        controls.check = [&](bool start) -> wxString {
            try {
                if (start) {
                    if (downloading.valid())
                        return T("Please wait for the download to finish", "Дождитесь завершения загрузки");
                    controls.available.reset();
                    updates(true);
                    settingsCheck = true;
                }
                if (checking.wait_for(0s) != std::future_status::ready)
                    return {};
                settingsCheck = false;
                controls.available = finishUpdateCheck();
                auto result = controls.available ? T("Available  v", "Доступна версия  v") + W(controls.available->version)
                                                 : T("Up to date", "Установлена актуальная версия");
                record(1, result);
                return result;
            } catch (...) {
                settingsCheck = false;
                auto error = checkFailure(ru);
                record(2, error);
                return error;
            }
        };
        controls.offer = [this](wxWindow* parent, const UpdateInfo& info, int tab, bool unsaved) {
            offerUpdate(parent, info, tab, unsaved);
            return downloading.valid() && !discardUpdate;
        };
    }
    settingsOpen = true;
    const bool accepted = editOptions(this, next, ru, controls, page);
    settingsOpen = false;
    if (!accepted)
        return;

    bool rebuild = next.language != prefs.language;
    if (!demo && next.startup != prefs.startup && !setStartup(next.startup)) {
        tell(T("Could not change startup", "Не удалось изменить автозапуск"));
        return;
    }

    if (next.autoProfile != prefs.autoProfile) {
        refreshPending = true;
        checkingProfile = -1;
        manualProfile = false;
        nextProfileProbe = scan = {};
    }

    next.dialogs = prefs.dialogs;
    next.checked = prefs.checked;
    next.availableVersion = prefs.availableVersion;
    next.hideUpdateDialog = prefs.hideUpdateDialog;
    next.profiles = prefs.profiles;
    next.active = prefs.active;
    if (!next.trafficLog)
        next.appLog = false;
    prefs = std::move(next);
    lastTip.clear();
    if (rebuild) {
        capture();
        build();
        if (demo && !state.period.empty())
            state.period = T("Daily", "Сутки").utf8_string();
        bindProfileFields();
        renderLists();
        book->ChangeSelection(3);
        position();
    }
    if (!rebuild)
        renderLists();
    trafficUpdate();
    refreshView();
    save();
}
void Frame::removeData(bool all) {
    if (!ready() || !ask(all ? T("Delete all profiles, credentials, preferences and logs, then exit?",
                                 "Удалить все профили, пароли, настройки и журналы и закрыть приложение?")
                             : T("Reset preferences and automation? Keep accounts.",
                                 "Сбросить настройки и автоматику, сохранив аккаунты?")))
        return;
    if (!ready())
        return;
    if (!demo && !setStartup(false)) {
        tell(T("Could not disable startup", "Не удалось отключить автозапуск"));
        return;
    }
    if (all) {
        if (!demo)
            try {
                clientWatch.stop();
                trafficUpdate(nullptr, true);
                monitorApps(true);
                trafficWriter.reset();
                clearTrafficLogs(trafficLogDirectory());
                clearLogs(logPath());
                auto path = configPath();
                std::filesystem::remove(path);
                path += L".tmp";
                std::filesystem::remove(path);
            } catch (...) {
                trafficUpdate();
                tell(T("Some files could not be deleted", "Не все файлы удалось удалить"));
                return;
            }
        cancelSession();
        closing = true;
        timer.Stop();
        Destroy();
        return;
    }
    Preferences clean;
    clean.active = prefs.active;
    clean.profiles = prefs.profiles;
    for (auto& f : clean.profiles) {
        f.autoMeter = false;
        f.keepWifi = false;
        f.disableKeepAlive = false;
        f.automation = {};
        f.flags = {};
        f.warning = Profile{}.warning;
    }
    prefs = clean;
    if (HasFlag(wxSTAY_ON_TOP))
        ToggleWindowStyle(wxSTAY_ON_TOP);
    build();
    loadProfile();
}
void Frame::portal(bool webmail) {
    if (demo || !state.trusted) {
        tell(T("Confirm the server first", "Сначала подтвердите сервер"));
        return;
    }
    auto origin = W(profile().server);
    if (!origin.Contains("://"))
        origin = "http://" + origin;
    if (!origin.EndsWith("/"))
        origin += "/";
    wxLaunchDefaultBrowser(origin + (webmail ? "webmail" : ""));
}
static bool matchesLog(int filter, int level) {
    return filter == 0 || (filter == 6 ? level != 4 : filter == level + 1);
}
void Frame::addLog(int level, std::string line, Clock::time_point added) {
    while (!history.empty() && added - history.front().added > 24h) {
        if (!logRows.empty() && logRows.front() == &history.front()) {
            logRows.pop_front();
            if (logEnd && --logEnd == 0)
                logEnd = (std::min)(logPageSize, logRows.size());
        }
        history.pop_front();
    }
    history.push_back({added, level, std::move(line)});
    if (matchesLog(logFilter, level))
        logRows.push_back(&history.back());
}
void Frame::flushDebug() {
    DebugLog::Batch batch;
    {
        std::lock_guard lock(debugLog->mutex);
        batch.swap(debugLog->lines);
    }
    if (batch.empty())
        return;
    const auto previousRows = logRows.size();
    std::string file;
    for (auto& [level, line] : batch) {
        if (!demo && prefs.logFile) {
            if (!file.empty())
                file += "\r\n";
            file += line;
        }
        addLog(level, std::move(line));
    }
    if (!file.empty())
        try {
            appendLog(logPath(), file);
        } catch (...) {
            prefs.logFile = false;
        }
    if (logView && book->GetSelection() == 4 &&
        (logRows.size() != previousRows || matchesLog(filter->GetSelection(), 4)))
        showLogPage();
}
void Frame::record(int level, wxString text) {
    flushDebug();
    static const char* levels[] = {"INFO", "OK", "WARN", "ERROR"};
    auto line = logTimestamp() + "   " + levels[level] + "   " + S(text);
    addLog(level, line);
    if (logView)
        showLogPage();
    if (!demo && prefs.logFile)
        try {
            appendLog(logPath(), line);
        } catch (...) {
            prefs.logFile = false;
        }
}
void Frame::renderLog() {
    logFilter = filter->GetSelection();
    logRows.clear();
    for (const auto& entry : history)
        if (matchesLog(logFilter, entry.level))
            logRows.push_back(&entry);
    logEnd = 0;
    showLogPage();
}
void Frame::showLogPage() {
    if (logFilter != filter->GetSelection()) {
        renderLog();
        return;
    }
    const auto end = logEnd ? logEnd : logRows.size();
    const auto begin = end > logPageSize ? end - logPageSize : 0;
    olderLog->Enable(begin != 0);
    newerLog->Enable(end < logRows.size());
    std::string text;
    for (auto i = begin; i < end; ++i)
        text += logRows[i]->line + "\n";
    const auto pos = logView->GetInsertionPoint();
    logView->ChangeValue(W(text));
    logView->ShowPosition(!logEnd && autoScroll->IsChecked() ? logView->GetLastPosition() : pos);
}
std::string Frame::logText() const {
    std::string text;
    for (const auto* entry : logRows)
        text += entry->line + "\n";
    return text;
}
void Frame::notify(int bit, wxString text) {
    record(bit == 0 || bit == 2 || bit == 3 || bit == 7 ? 1 : 2, text);
    if (tray && prefs.notify && (prefs.notifications & (1 << bit)))
        tray->ShowBalloon("Quota Desktop", text);
}
void Frame::copy(wxString text) {
    if (wxTheClipboard->Open()) {
        wxTheClipboard->SetData(new wxTextDataObject(text));
        wxTheClipboard->Flush();
        wxTheClipboard->Close();
    }
}
void Frame::report() {
    wxDialog d(this, wxID_ANY, T("Diagnostics", "Диагностика"));
    auto z = new wxBoxSizer(wxVERTICAL);
    d.SetSizer(z);
    z->Add(new wxStaticText(&d, wxID_ANY,
                            T("Do not send this report to Dualog", "Не отправляйте этот отчёт в Dualog")),
           0, wxALL, 12);
    auto anon = check(&d, row(z), T("Hide network details", "Обезличить отчёт"), true);
    auto t = new wxTextCtrl(&d, wxID_ANY, "", wxDefaultPosition, FromDIP(wxSize(410, 205)),
                            wxTE_MULTILINE | wxTE_READONLY);
    z->Add(t, 1, wxALL, 10);
    auto fillReport = [&] {
        wxString msg =
            W("Quota Desktop " QUOTA_VERSION "\n") + wxGetOsDescription() +
            wxString::Format("\nServer reachable: %d\nTrusted: %d\nAuthenticated: %d\nConnected: %d\nOwner "
                             "verified: %d\nQuota known: %d\n",
                             int(state.reachable), int(state.trusted), int(state.authenticated),
                             int(state.connected), int(state.ownerKnown && !state.foreign), int(state.quotaKnown));
        if (!anon->GetValue())
            msg += address->GetLabel() + "\n" + W(profile().server) + "   " + W(state.vessel) + "\n" +
                   W(profile().ssid);
        t->ChangeValue(msg);
    };
    fillReport();
    anon->Bind(wxEVT_CHECKBOX, [&](auto&) { fillReport(); });
    auto r = row(z);
    button(&d, r, T("Copy", "Копировать"), [&] { copy(t->GetValue()); }, 1);
    button(&d, r, T("Close", "Закрыть"), [&] { d.EndModal(wxID_CLOSE); }, 1);
    d.Fit();
    d.ShowModal();
}
void Frame::writeFile(bool csv) {
    wxFileDialog dlg(this, T("Save", "Сохранить"), "", csv ? "usage.csv" : "quota.log",
                     csv ? "CSV|*.csv" : "Log|*.log", wxFD_SAVE | wxFD_OVERWRITE_PROMPT);
    if (dlg.ShowModal() != wxID_OK)
        return;
    std::ofstream out(std::filesystem::path(dlg.GetPath().ToStdWstring()), std::ios::binary);
    out << "\xef\xbb\xbf";
    if (csv) {
        auto quote = [](std::string v) {
            if (!v.empty() && v.find_first_of("=+-@\t\r\n ") == 0)
                v = "'" + v;
            std::string text = "\"";
            for (char ch : v)
                text += ch == '"' ? "\"\"" : std::string(1, ch);
            return text + "\"";
        };
        out << "Provider,Date,MB\r\n";
        for (const auto& c : usageRows())
            for (auto& d : c.days)
                out << quote(c.name) << "," << quote(d.date) << "," << d.mb << "\r\n";
    } else
        for (const auto* entry : logRows)
            out << entry->line << "\r\n";
    out.close();
    if (!out)
        tell(T("Save failed", "Ошибка сохранения"));
}
void Frame::helpMenu() {
    if (closing || helpOpen || !IsEnabled() || !IsShown() || IsIconized())
        return;
    wxMenu menu;
    menu.Append(wxID_ABOUT, T("About", "О программе"));
    const auto update = menu.Append(wxID_ANY, T("Check for updates", "Проверить обновления"));
    update->Enable(!demo && !downloading.valid() && !offerOpen);
    menu.AppendSeparator();
    const auto website = menu.Append(wxID_ANY, T("Project website", "Сайт программы"));
    const auto github = menu.Append(wxID_ANY, "GitHub");
    const auto readme = menu.Append(wxID_ANY, T("Documentation (README)", "Документация (README)"));
    const auto releases = menu.Append(wxID_ANY, T("Release history", "История выпусков"));
    const auto support = menu.Append(wxID_ANY, T("Dualog support", "Справка Dualog"));
    RECT rect{};
    wxPoint anchor(0, 0);
    if (helpButton && ::GetWindowRect(helpButton, &rect))
        anchor = ScreenToClient(wxPoint(rect.left, rect.bottom));
    SetForegroundWindow(HWND(GetHandle()));
    helpOpen = true;
    const int choice = GetPopupMenuSelectionFromUser(menu, anchor);
    helpOpen = false;
    if (closing || choice == wxID_NONE)
        return;
    if (choice == wxID_ABOUT)
        return showAbout();
    if (choice == update->GetId())
        return updates(true);
    wxString url = "https://github.com/Weegley/QuotaDesktop";
    if (choice == website->GetId())
        url = T("https://weegley.github.io/QuotaDesktop/", "https://weegley.github.io/QuotaDesktop/ru/");
    else if (choice == readme->GetId())
        url += T("/blob/main/README.md", "/blob/main/README_RU.md");
    else if (choice == releases->GetId())
        url += "/releases";
    else if (choice == support->GetId())
        url = "https://support.dualog.com/";
    else if (choice != github->GetId())
        return;
    if (!wxLaunchDefaultBrowser(url))
        tell(T("Could not open the link", "Не удалось открыть ссылку"));
}
void Frame::showAbout() {
    wxDialog d(this, wxID_ANY, T("About", "О программе"));
    auto body = new wxBoxSizer(wxVERTICAL);
    auto heading = new wxBoxSizer(wxHORIZONTAL);
    const int gap = d.FromDIP(12);
    const int side = d.FromDIP(48);
    wxIcon logo;
    logo.CreateFromHICON((WXHICON)LoadImageW(GetModuleHandleW(nullptr), MAKEINTRESOURCEW(101), IMAGE_ICON,
                                           side, side, 0));
    heading->Add(new wxStaticBitmap(&d, wxID_ANY, logo), 0, wxALIGN_CENTER_VERTICAL | wxRIGHT, gap);
    auto title = new wxBoxSizer(wxVERTICAL);
    auto name = new wxStaticText(&d, wxID_ANY, "Quota Desktop");
    name->SetFont(d.GetFont().Larger().Larger().Bold());
    title->Add(name, 0, wxBOTTOM, d.FromDIP(3));
    title->Add(new wxStaticText(&d, wxID_ANY, T("Version ", "Версия ") + W(QUOTA_VERSION "  ·  Windows x64")));
    heading->Add(title, 0, wxALIGN_CENTER_VERTICAL);
    body->Add(heading, 0, wxBOTTOM, gap);
    auto description = new wxStaticText(&d, wxID_ANY,
        T("An independent Dualog client for ship crews. Track data usage, manage devices and automatically renew your internet session.",
          "Неофициальный клиент Dualog для экипажа судна. Помогает следить за расходом трафика, управлять устройствами и автоматически продлевать интернет-сессию."));
    description->Wrap(d.FromDIP(356));
    body->Add(description, 0, wxBOTTOM, gap);
    auto author = new wxBoxSizer(wxHORIZONTAL);
    author->Add(new wxStaticText(&d, wxID_ANY, T("Author", "Автор")), 0, wxALIGN_CENTER_VERTICAL | wxRIGHT, gap);
    author->Add(new wxHyperlinkCtrl(&d, wxID_ANY, "Weegley", "https://github.com/Weegley"), 0, wxALIGN_CENTER_VERTICAL);
    body->Add(author, 0, wxBOTTOM, d.FromDIP(5));
    body->Add(new wxStaticText(&d, wxID_ANY, W("© 2026 Quota Desktop contributors  ·  MIT")), 0, wxBOTTOM, gap);
    body->Add(new wxStaticLine(&d), 0, wxEXPAND | wxBOTTOM, gap);
    auto buttons = new wxBoxSizer(wxHORIZONTAL);
    auto licenses = new wxButton(&d, wxID_ANY, T("Licenses", "Лицензии"));
    licenses->Bind(wxEVT_BUTTON, [&](auto&) {
        const auto module = GetModuleHandleW(nullptr);
        const auto resource = FindResourceW(module, MAKEINTRESOURCEW(102), RT_RCDATA);
        const auto size = resource ? SizeofResource(module, resource) : 0;
        const auto data = size ? static_cast<const char*>(LockResource(LoadResource(module, resource))) : nullptr;
        if (!data) {
            wxMessageBox(T("Cannot load licenses", "Не удалось загрузить лицензии"), "Quota Desktop", wxOK, &d);
            return;
        }
        wxDialog viewer(&d, wxID_ANY, T("Licenses", "Лицензии"), wxDefaultPosition, d.FromDIP(wxSize(520, 410)),
                        wxDEFAULT_DIALOG_STYLE | wxRESIZE_BORDER);
        auto layout = new wxBoxSizer(wxVERTICAL);
        layout->Add(new wxTextCtrl(&viewer, wxID_ANY, wxString::FromUTF8(data, size), wxDefaultPosition,
                                   wxDefaultSize, wxTE_READONLY | wxTE_MULTILINE), 1, wxEXPAND | wxALL, gap);
        layout->Add(viewer.CreateButtonSizer(wxOK), 0, wxALIGN_RIGHT | wxRIGHT | wxBOTTOM, gap);
        viewer.SetSizer(layout);
        viewer.CentreOnParent();
        showResizable(viewer, "licenses");
    });
    buttons->Add(licenses);
    buttons->AddStretchSpacer();
    auto ok = new wxButton(&d, wxID_OK);
    ok->SetDefault();
    buttons->Add(ok);
    body->Add(buttons, 0, wxEXPAND);
    auto outer = new wxBoxSizer(wxVERTICAL);
    outer->Add(body, 1, wxEXPAND | wxALL, d.FromDIP(18));
    d.SetSizerAndFit(outer);
    d.CentreOnParent();
    d.ShowModal();
}
void Frame::showUpdateStatus() {
    bool available = IsNewerVersion(prefs.availableVersion, QUOTA_VERSION);
    updatePanel->Show(available);
    if (available)
        updateLabel->SetLabelText(T("Update available  v", "Доступно обновление  v") + W(prefs.availableVersion));
    reviewUpdate->Enable(!demo && !downloading.valid());
}
void Frame::updates(bool manual) {
    if (manual)
        settingsCheck = false;
    if (checking.valid()) {
        manualCheck |= manual;
        return;
    }
    if (demo || downloading.valid() || offerOpen) {
        if (manual)
            tell(T("Unavailable in demo or busy", "Недоступно в демо или занято"));
        return;
    }
    manualCheck = manual;
    checkStarted = Clock::now();
    debugLog->add(std::string("update check installed=") + QUOTA_VERSION + " manual=" + std::to_string(manual));
    retryCheck = Clock::now() + 1h;
    checking = std::async(std::launch::async, [lang = ru, log = debugLog] {
        return CheckForUpdate(QUOTA_VERSION, updateRepository, lang, [log](std::string_view reason) {
            log->add("update check retry=1 reason=" + std::string(reason));
        });
    });
    record(0, T("Checking for updates", "Проверка обновлений"));
}

std::optional<UpdateInfo> Frame::finishUpdateCheck() {
    const auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - checkStarted);
    std::optional<UpdateInfo> info;
    try {
        info = checking.get();
    } catch (const std::runtime_error& e) {
        debugLog->add("update check failed ms=" + std::to_string(elapsed.count()) + " reason=" + e.what());
        throw;
    } catch (...) {
        debugLog->add("update check failed ms=" + std::to_string(elapsed.count()));
        throw;
    }
    debugLog->add("update check ms=" + std::to_string(elapsed.count()) +
                  " available=" + (info ? info->version : "none"));
    const bool hadPanel = updatePanel->IsShown();
    prefs.availableVersion = info ? info->version : "";
    prefs.checked = std::time(nullptr);
    save();
    showUpdateStatus();
    if (hadPanel != updatePanel->IsShown())
        position(true);
    return info;
}

Frame::DownloadGate Frame::downloadGate() const {
    if (state.quotaBlocked)
        return DownloadGate::Limit;
    if (state.foreign || (state.authenticated && state.reachable && !state.ownerKnown))
        return DownloadGate::Owner;
    if (!state.connected)
        return DownloadGate::Allow;
    if (!own())
        return DownloadGate::Owner;
    if (state.nextRenew >= 0 && state.nextRenew < 120)
        return DownloadGate::Renewal;
    return state.quotaKnown ? DownloadGate::Allow : DownloadGate::ConfirmTraffic;
}

void Frame::updatePoll() {
    if (helpOpen || offerOpen || ((settingsOpen || !IsEnabled()) && !discardUpdate) || busy())
        return;
    if (downloading.valid() && downloading.wait_for(0s) == std::future_status::ready) {
        if (discardUpdate) {
            downloading = {};
            *partialUpdate = {};
            discardUpdate = false;
            showUpdateStatus();
            record(0, T("Update cancelled", "Обновление отменено"));
            return;
        }
        // Traffic has already been spent. Only an imminent renewal needs
        // priority over restarting.
        if (downloadGate() == DownloadGate::Renewal) {
            updateLabel->SetLabelText(T("Waiting for session renewal", "Ожидание продления сессии"));
            return;
        }
        auto stage = T("Download and verification", "Загрузка и проверка");
        auto failed = [&](wxString detail) {
            showUpdateStatus();
            refreshView();
            auto message = T("Update failed", "Не удалось обновить приложение") + "\n" + stage + "\n" + detail;
            record(3, message);
            wxMessageBox(message, "Quota Desktop", wxOK | wxICON_ERROR, this);
        };
        try {
            auto install = downloading.get();
            debugLog->add("update verified ms=" + std::to_string(
                std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - downloadStarted).count()));
            flushDebug();
            stage = T("Starting the update helper", "Запуск помощника обновления");
            clientWatch.stop();
            install();
            prefs.resumeVersion = restartVersion;
            prefs.resumeTab = book->GetSelection();
            prefs.resumeSettings = restartPage;
            stage = T("Closing the application", "Завершение приложения");
            quit();
        } catch (const std::runtime_error& error) {
            debugLog->add("update failed ms=" + std::to_string(
                std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - downloadStarted).count()) +
                " reason=" + error.what());
            failed(W(UpdateErrorMessage(error, ru)));
        } catch (...) {
            failed(T("Unexpected error", "Непредвиденная ошибка"));
        }
        return;
    }
    if (!checking.valid() || checking.wait_for(0s) != std::future_status::ready || busy() || !IsEnabled())
        return;
    offerOpen = true;
    struct Release {
        bool& flag;
        ~Release() { flag = false; }
    } release{offerOpen};
    try {
        auto info = finishUpdateCheck();
        if (settingsCheck) {
            settingsCheck = false;
            return;
        }
        if (!info) {
            if (manualCheck)
                tell(T("Up to date", "Установлена актуальная версия"));
            return;
        }
        if (!manualCheck) {
            if (prefs.hideUpdateDialog || !prefs.frequency)
                return;
            notify(9, T("Update available  ", "Доступно обновление  ") + W(info->version));
            if (!IsShown() || IsIconized() || !(prefs.notifications & (1 << 9)) || !prefs.notify)
                return;
        }
        offerUpdate(this, *info);
    } catch (...) {
        auto error = checkFailure(ru);
        record(2, error);
        if (manualCheck && !settingsCheck)
            tell(error);
        settingsCheck = false;
    }
}
void Frame::offerUpdate(wxWindow* parent, const UpdateInfo& info, int page, bool unsaved) {
    if (page < 0 && !manualCheck && downloadGate() != DownloadGate::Allow)
        return;
    wxDialog d(parent, wxID_ANY, T("Update available", "Доступно обновление"), wxDefaultPosition,
               FromDIP(wxSize(480, 420)), wxDEFAULT_DIALOG_STYLE | wxRESIZE_BORDER);
    auto z = new wxBoxSizer(wxVERTICAL);
    d.SetSizer(z);
    label(&d, row(z),
          "Quota Desktop   " + W(info.version) + wxString::Format("     %.2f MB", info.size / 1000000.),
          true, 1);
    label(&d, row(z), T("Changes since v", "Изменения с версии v") + W(QUOTA_VERSION), false, 1);
    z->Add(new wxTextCtrl(&d, wxID_ANY, W(info.notes), wxDefaultPosition, wxDefaultSize,
                          wxTE_MULTILINE | wxTE_READONLY),
           1, wxALL | wxEXPAND, 10);
    auto suppress = check(&d, row(z), T("Don't show again", "Не показывать снова"), prefs.hideUpdateDialog);
    suppress->SetToolTip(T("Keep scheduled checks and show updates only in the main window.",
                           "Сохранить проверки по расписанию и показывать обновления только на главном окне."));
    auto r = row(z);
    // The background worker owns the prefix until its future has been consumed.
    const bool resume = !downloading.valid() && partialUpdate->sha256 == info.sha256 &&
                        !partialUpdate->bytes.empty() && partialUpdate->bytes.size() < info.size;
    auto received = std::make_shared<std::atomic_uint64_t>(resume ? partialUpdate->bytes.size() : 0);
    auto cancelled = std::make_shared<std::atomic_bool>(false);
    auto retrying = std::make_shared<std::atomic_bool>(false);
    auto downloadBar = new wxGauge(&d, wxID_ANY, 100);
    z->Insert(z->GetItemCount() - 1, downloadBar, 0, wxEXPAND | wxLEFT | wxRIGHT, 10);
    downloadBar->Hide();
    auto status = label(&d, r, "", false, 1);
    status->Hide();
    wxTimer progress(&d);
    auto renderProgress = [&] {
        auto bytes = received->load();
        downloadBar->SetValue(int(bytes * 100 / info.size));
        status->SetLabel(retrying->load() ? T("Reconnecting to GitHub…", "Повторное подключение к GitHub…")
                                                     : downloadStatus(bytes, info.size, ru));
    };
    d.Bind(wxEVT_TIMER, [&](wxTimerEvent&) {
        renderProgress();
        if (downloading.wait_for(0s) == std::future_status::ready) {
            progress.Stop();
            d.EndModal(wxID_OK);
        }
    }, progress.GetId());
    auto later = button(&d, r, T("Later", "Позже"), [&] { d.EndModal(wxID_NO); });
    later->SetDefault();
    wxButton* start = nullptr;
    start = button(&d, r, resume ? T("Resume and restart", "Докачать и перезапустить")
                                 : T("Download and restart", "Скачать и перезапустить"), [&] {
        if (closing || downloading.valid())
            return;
        if (unsaved &&
            wxMessageBox(T("Restarting will discard unsaved settings. Continue?",
                           "При перезапуске несохранённые настройки будут потеряны. Продолжить?"),
                         d.GetTitle(), wxYES_NO | wxNO_DEFAULT | wxICON_WARNING, &d) != wxYES)
            return;
        bool confirmed = false;
        if (downloadGate() == DownloadGate::ConfirmTraffic) {
            debugLog->add("update download requires confirmation: quota unknown");
            const auto warning = T("Remaining quota is unknown. Traffic may be billed. ",
                                   "Остаток квоты неизвестен. Трафик может быть платным. ") +
                                 (resume ? T("Resume downloading ", "Докачать ") : T("Download ", "Скачать ")) +
                                 wxString::Format("%.2f MB?", (info.size - received->load()) / 1000000.);
            if (wxMessageBox(warning, d.GetTitle(), wxYES_NO | wxNO_DEFAULT | wxICON_WARNING, &d) != wxYES)
                return;
            confirmed = true;
        }
        // Session polling continues while the confirmation is open.
        if (closing || downloading.valid())
            return;
        const bool idle = ready();
        const auto gate = downloadGate();
        wxString reason;
        if (!idle)
            reason = T("Wait for the session operation to finish", "Дождитесь завершения операции с сессией");
        else if (gate == DownloadGate::Limit)
            reason = T("Quota limit reached", "Достигнут лимит квоты");
        else if (gate == DownloadGate::Owner)
            reason = T("Cannot verify session owner", "Не удалось определить владельца подключения");
        else if (gate == DownloadGate::Renewal)
            reason = T("Try again after session renewal", "Повторите после продления сессии");
        else if (gate == DownloadGate::ConfirmTraffic && !confirmed)
            reason = T("Quota changed. Try again", "Квота изменилась. Повторите попытку");
        if (!reason.empty()) {
            debugLog->add("update download blocked: " + S(reason));
            wxMessageBox(reason, "Quota Desktop", wxOK | wxICON_INFORMATION, &d);
            return;
        }
        try {
            downloadStarted = Clock::now();
            debugLog->add("update download version=" + info.version + " bytes=" + std::to_string(info.size) +
                          " trafficConfirmed=" + std::to_string(confirmed));
            downloading = std::async(std::launch::async, [v = info, received, cancelled, retrying, log = debugLog, lang = ru, partial = partialUpdate] {
                try {
                    return PrepareUpdate(v, [received, cancelled, retrying](auto n) {
                        if (cancelled->load())
                            throw std::runtime_error("Download cancelled");
                        if (received->exchange(n) < n)
                            retrying->store(false);
                    }, [retrying, log, received](std::string_view reason) {
                        retrying->store(true);
                        log->add("update download retry=1 offset=" + std::to_string(received->load()) +
                                 " reason=" + std::string(reason));
                    }, partial.get());
                } catch (const std::runtime_error& e) {
                    const auto bytes = received->load();
                    log->add("update download received=" + std::to_string(bytes) + " reason=" + e.what());
                    if (bytes && bytes < v.size && !cancelled->load()) {
                        const auto amount = std::to_string(bytes) + " / " + std::to_string(v.size);
                        const auto message = partial->bytes.empty()
                            ? (lang ? " байт. Повторная загрузка начнётся сначала." :
                                      " bytes. A new download will start from the beginning.")
                            : (lang ? " байт. Можно докачать до закрытия программы." :
                                      " bytes. You can resume before closing the app.");
                        throw std::runtime_error(UpdateErrorMessage(e, lang) + " " + amount + message);
                    }
                    throw;
                }
            });
        } catch (...) {
            d.EndModal(wxID_ABORT);
            return;
        }
        restartPage = page;
        restartVersion = info.version;
        start->Hide();
        later->SetLabel(T("Restart in background", "В фоне с перезапуском"));
        later->SetMinSize(later->GetBestSize());
        later->SetFocus();
        d.SetTitle(T("Downloading update", "Загрузка обновления"));
        record(0, d.GetTitle());
        downloadBar->Show();
        status->Show();
        renderProgress();
        d.Layout();
        if (!progress.Start(100))
            d.EndModal(wxID_CANCEL);
    }, 1);
    d.SetMinSize(d.FromDIP(wxSize(460, 250)));
    const int choice = showResizable(d, "update");
    progress.Stop();
    if (prefs.hideUpdateDialog != suppress->GetValue()) {
        prefs.hideUpdateDialog = suppress->GetValue();
        save();
    }
    showUpdateStatus();
    if (choice == wxID_ABORT)
        tell(T("Cannot start download", "Не удалось начать загрузку"));
    if (downloading.valid() && choice != wxID_OK && choice != wxID_NO) {
        cancelled->store(true);
        discardUpdate = true;
    }
    refreshView();
}
} // namespace quota
