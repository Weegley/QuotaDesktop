#include "ui.h"
#include <wx/statline.h>
#include <wx/textdlg.h>
namespace quota {
static wxListCtrl* table(wxWindow* parent, wxSizer* z, std::initializer_list<std::pair<wxString, int>> columns,
                         int stretch) {
    auto l = new wxListCtrl(parent, wxID_ANY, wxDefaultPosition, wxDefaultSize,
                            wxLC_REPORT | wxLC_SINGLE_SEL | wxLC_HRULES);
    for (auto& [title, width] : columns)
        l->AppendColumn(title, wxLIST_FORMAT_LEFT, parent->FromDIP(width));
    l->SetMinSize(parent->FromDIP(wxSize(150, 75)));
    z->Add(l, stretch, wxEXPAND | wxTOP | wxBOTTOM, 5);
    return l;
}
void Frame::build() {
    usagePending = false;
    Freeze();
    if (root) {
        GetSizer()->Detach(root);
        root->Destroy();
    } else
        SetSizer(new wxBoxSizer(wxVERTICAL));
    ru = prefs.language == 2 || (!prefs.language && PRIMARYLANGID(GetUserDefaultUILanguage()) == LANG_RUSSIAN);
    root = new wxPanel(this);
    GetSizer()->Add(root, 1, wxEXPAND);
    auto outer = new wxBoxSizer(wxVERTICAL);
    root->SetSizer(outer);
    auto top = new wxPanel(root);
    top->SetBackgroundColour("#12344A");
    outer->Add(top, 0, wxEXPAND);
    auto header = new wxBoxSizer(wxVERTICAL);
    top->SetSizer(header);
    auto h = new wxBoxSizer(wxHORIZONTAL);
    header->Add(h, 0, wxEXPAND | wxTOP, FromDIP(10));
    auto title = new wxBoxSizer(wxVERTICAL);
    h->Add(title, 1, wxLEFT | wxALIGN_CENTER_VERTICAL, FromDIP(10));
    headline = label(top, row(title), "Quota Desktop", true, 1);
    headline->SetFont(GetFont().Larger().Bold());
    headline->SetForegroundColour(*wxWHITE);
    headline->SetMinSize({1, headline->GetCharHeight() + 4});
    auto tools = new wxBoxSizer(wxHORIZONTAL);
    h->Add(tools, 0, wxALIGN_CENTER_VERTICAL | wxRIGHT, 6);
    pin = check(top, tools, T("On top", "Поверх"), prefs.pin);
    pin->SetForegroundColour(*wxWHITE);
    pin->Bind(wxEVT_CHECKBOX, [this](auto&) {
        prefs.pin = pin->IsChecked();
        ToggleWindowStyle(wxSTAY_ON_TOP);
        save();
    });
    mode = button(top, tools, " ", [this] { toggle(); });
    auto subtitle = new wxBoxSizer(wxVERTICAL);
    header->Add(subtitle, 0, wxEXPAND | wxLEFT | wxRIGHT | wxBOTTOM, FromDIP(10));
    detail = label(top, row(subtitle), " ", false, 1);
    detail->SetForegroundColour("#9BE4D9");
    mini = new wxPanel(root);
    outer->Add(mini, 1, wxEXPAND | wxALL, 9);
    auto mz = new wxBoxSizer(wxVERTICAL);
    mini->SetSizer(mz);
    small = label(mini, row(mz), " ", true, 1);
    smallGauge = quotaBar(mini, 10);
    mz->Add(smallGauge, 0, wxEXPAND);
    smallTime = label(mini, row(mz), " ", false, 1);
    mz->AddStretchSpacer();
    auto mr = row(mz);
    miniRenew = button(mini, mr, T("Renew", "Продлить"), [this] { run(Action::Renew); }, 1);
    quick = button(
        mini, mr, T("Disconnect", "Отключить"),
        [this] { run(state.connected ? Action::Disconnect : Action::Connect); }, 1);
    book = new wxNotebook(root, wxID_ANY);
    outer->Add(book, 1, wxEXPAND | wxLEFT | wxRIGHT | wxTOP, 8);
    wxWindow* p;
    wxBoxSizer* z;
    auto page = [&](wxString text) {
        auto scroll = new wxScrolledWindow(book, wxID_ANY, wxDefaultPosition, wxDefaultSize,
                                           wxHSCROLL | wxVSCROLL | wxTAB_TRAVERSAL);
        scroll->SetScrollRate(FromDIP(12), FromDIP(12));
        p = scroll;
        z = new wxBoxSizer(wxVERTICAL);
        auto border = new wxBoxSizer(wxVERTICAL);
        p->SetSizer(border);
        border->Add(z, 1, wxEXPAND | wxALL, FromDIP(10));
        book->AddPage(p, text);
    };
    auto line = [&] { z->Add(new wxStaticLine(p), 0, wxEXPAND | wxTOP | wxBOTTOM, 7); };
    page(T("Internet", "Интернет"));
    account = label(p, row(z), " ", true, 1);
    conditions = label(p, row(z), " ", false, 1);
    line();
    usage = label(p, row(z), " ", true, 1);
    gauge = quotaBar(p, 14);
    z->Add(gauge, 0, wxEXPAND | wxBOTTOM, 4);
    reset = label(p, row(z), " ", false, 1);
    estimate = label(p, row(z), " ", false, 1);
    line();
    auto r = row(z);
    sessionTime = label(p, r, " ", true, 1);
    renew = button(p, r, T("Renew", "Продлить"), [this] { run(Action::Renew); });
    renewTime = label(p, row(z), " ", false, 1);
    last = label(p, row(z), " ", false, 1);
    line();

    z->AddStretchSpacer();
    r = row(z);
    connect = button(p, r, T("Connect", "Подключить"), [this] { run(Action::Connect); }, 1);
    disconnect = button(p, r, T("Disconnect", "Отключить"), [this] { run(Action::Disconnect); }, 1);
    page(T("My Devices", "Устройства"));
    deviceTitle = label(p, row(z), " ", true, 1);
    devices = table(p, z,
                    {{T("Device", "Устройство"), 105},
                     {"IP", 120},
                     {T("Since (UTC)", "С (UTC)"), 175},
                     {T("Time left", "Осталось"), 93}},
                    1);
    devices->Bind(wxEVT_CONTEXT_MENU, [this](wxContextMenuEvent& event) {
        int flags = 0;
        const auto point = event.GetPosition();
        const long index = point == wxDefaultPosition
                               ? devices->GetNextItem(-1, wxLIST_NEXT_ALL, wxLIST_STATE_SELECTED)
                               : devices->HitTest(devices->ScreenToClient(point), flags);
        if (index < 0)
            return;
        const auto key = trafficAccountKey();
        const auto deviceAddress = normalizeIp(S(devices->GetItemText(index, 1)));
        if (key.empty() || deviceAddress.empty())
            return;
        const auto accountList = prefs.whitelists.find(key);
        const bool known = accountList != prefs.whitelists.end() && accountList->second.contains(deviceAddress);
        wxMenu menu;
        const auto action = menu.Append(wxID_ANY, known ? T("Remove from whitelist", "Удалить из белого списка")
                                                        : T("Add to whitelist", "Добавить в белый список"));
        if (devices->GetPopupMenuSelectionFromUser(menu) != action->GetId())
            return;
        wxString description;
        if (!known) {
            wxTextEntryDialog dialog(this,
                                     W(deviceAddress) + "\n" + T("Description (optional)", "Описание (необязательно)"),
                                     T("Add to whitelist", "Добавить в белый список"));
            dialog.SetMaxLength(256);
            dialog.FindWindow(wxID_CANCEL)->SetLabel(T("Cancel", "Отмена"));
            if (showResizable(dialog, "whitelistDescription") != wxID_OK)
                return;
            description = dialog.GetValue().Trim().Trim(false);
        }
        // A poll or a profile switch can complete while the menu or dialog is open.
        if (closing || key != trafficAccountKey())
            return;
        auto& entries = prefs.whitelists[key];
        if (known) {
            entries.erase(deviceAddress);
            if (entries.empty())
                prefs.whitelists.erase(key);
        } else
            entries.try_emplace(deviceAddress, S(description));
        renderLists();
        save();
    });
    r = row(z);
    refresh = button(p, r, T("Refresh", "Обновить"), [this] { run(Action::Refresh); });
    r->AddStretchSpacer();
    kick = button(p, r, T("Disconnect device", "Отключить устройство"), [this] { disconnectDevice(); });
    page(T("Data Usage", "Расход"));
    label(p, row(z), T("Account usage by provider", "Расход аккаунта по каналам"), true, 1);
    totals =
        table(p, z, {{T("Provider", "Канал"), 155}, {T("Used / limit", "Расход / лимит"), 180}, {"%", 150}}, 54);
    totals->Bind(wxEVT_LIST_ITEM_SELECTED, [this](wxListEvent& event) {
        const auto index = event.GetIndex();
        if (index >= 0 && size_t(index) < usageRows().size()) {
            selectedCarrier = usageRows()[index].id;
            renderDays(index);
        }
    });
    r = row(z);
    dailyTitle = label(p, r, T("Daily usage", "По дням"), true, 1);
    dailyUpdated = label(p, r, " ", false, 1);
    dailyUpdated->SetWindowStyleFlag(dailyUpdated->GetWindowStyleFlag() | wxALIGN_RIGHT);
    days = table(p, z,
                 {{T("Date", "Дата"), 110},
                  {T("Traffic", "Расход"), 115},
                  {T("Relative to peak", "Относительно пика"), 250}},
                 46);
    r = row(z);
    readStats = button(p, r, T("Refresh", "Обновить"), [this] { run(Action::Usage); });
    button(p, r, T("Monitoring", "Мониторинг"), [this] { monitorDialog(); });
    dailyNote = label(p, r, " ", false, 1);
    button(p, r, T("Export CSV", "Экспорт CSV"), [this] { writeFile(true); });
    page(T("More", "Ещё"));
    r = row(z);
    label(p, r, T("Profile", "Профиль"), true);
    profiles = new wxChoice(p, wxID_ANY);
    profiles->SetMinSize(FromDIP(wxSize(120, -1)));
    r->Add(profiles, 1, wxRIGHT, 6);
    profiles->Bind(wxEVT_CHOICE, [this](auto&) {
        if (profiles->GetSelection() == prefs.active)
            return;
        if (!ready() || !stashLogin()) {
            profiles->SetSelection(prefs.active);
            return;
        }
        prefs.active = profiles->GetSelection();
        loadProfile();
    });
    r = row(z);
    button(p, r, T("New", "Создать"), [this] { profileDialog(ProfileAction::Create); }, 1);
    button(p, r, T("Edit", "Изменить"), [this] { profileDialog(ProfileAction::Edit); }, 1);
    button(p, r, T("Copy profile", "Копировать профиль"), [this] { profileDialog(ProfileAction::Copy); }, 2);
    button(
        p, r, T("Delete", "Удалить"),
        [this] {
            if (!ready() || !ask(T("Delete profile ", "Удалить профиль ") + W(profile().name) + "?") || !ready())
                return;
            if (!profile().meterOriginal.adapter.empty() &&
                !ask(T("Delete the saved original network cost too? Windows settings will stay as they are.",
                       "Удалить и сохранённый исходный режим сети? Настройка Windows останется без изменений.")))
                return;
            prefs.profiles.erase(prefs.profiles.begin() + prefs.active);
            if (prefs.profiles.empty())
                prefs.profiles.emplace_back();
            prefs.active = 0;
            loadProfile();
        },
        1);
    auto field = [&](wxString title, bool password = false) {
        r = row(z);
        auto t = label(p, r, title);
        t->SetMinSize({FromDIP(80), -1});
        auto edit =
            new wxTextCtrl(p, wxID_ANY, "", wxDefaultPosition, wxDefaultSize, password ? wxTE_PASSWORD : 0);
        r->Add(edit, 1, wxRIGHT, 6);
        edit->Bind(wxEVT_TEXT, [this](auto&) {
            dirty = true;
            if (profile().remember && !demo)
                draftDue = Clock::now() + 500ms;
            probeInfo.clear();
        });
        return edit;
    };
    host = field(T("Server", "Сервер"));
    button(p, r, T("Test connection", "Проверить связь"), [this] { testServer(false); });
    user = field(T("Login", "Логин"));
    pass = field(T("Password", "Пароль"), true);
    button(p, r, T("Show / hide", "Показать"), [this] {
        auto hwnd = HWND(pass->GetHandle());
        auto mask = SendMessageW(hwnd, EM_GETPASSWORDCHAR, 0, 0);
        SendMessageW(hwnd, EM_SETPASSWORDCHAR, mask ? 0 : 0x25cf, 0);
        pass->Refresh();
    });
    r = row(z);
    remember = check(p, r, T("Remember credentials", "Сохранить данные входа"), true);
    remember->Bind(wxEVT_CHECKBOX, [this](auto&) {
        profile().remember = remember->IsChecked();
        draftDue = dirty && profile().remember ? Clock::now() : Clock::time_point{};
        if (!remember->IsChecked()) {
            profile().encrypted.clear();
            pass->SetHint("");
        }
        save();
    });
    button(p, r, T("Forget password", "Забыть пароль"), [this] {
        if (ready() && ask(T("Delete saved password?", "Удалить сохранённый пароль?")) && ready()) {
            profile().encrypted.clear();
            pass->ChangeValue("");
            profile().draft.protectedPassword.clear();
            pass->SetHint("");
            save();
        }
    });
    r = row(z);
    loginButton = button(p, r, T("Login", "Войти"), [this] { testServer(true); }, 1);
    logout = button(p, r, T("Logout", "Выйти"), [this] { signOut(); }, 1);
    change = button(p, r, T("Change password", "Сменить пароль"), [this] { password(); }, 1);
    address = label(p, row(z), " ", false, 1);
    line();
    r = row(z);
    wallet = button(p, r, T("My wallet", "Кошелёк"), [this] { run(Action::Wallet); }, 1);
    mail = button(p, r, "Webmail", [this] { portal(true); }, 1);
    button(p, r, T("Portal", "Портал"), [this] { portal(false); }, 1);
    r = row(z);
    button(p, r, T("General settings", "Общие настройки"), [this] { prefsDialog(); }, 1);
    button(p, r, T("Diagnostics", "Диагностика"), [this] { report(); }, 1);
    button(p, r, T("About", "О программе"), [this] { showAbout(); }, 1);
    r = row(z);
    button(p, r, T("Sign-On preview", "Демо Sign-On"), [this] { previewHire(this, ru); }, 1);
    button(p, r, T("Reset settings", "Сброс настроек"), [this] { removeData(false); }, 1);
    button(p, r, T("Erase all data", "Удалить данные"), [this] { removeData(true); }, 1);
    page(T("Log", "Журнал"));
    r = row(z);
    filter = new wxChoice(p, wxID_ANY);
    for (auto level : {T("All", "Все"), W("INFO"), W("OK"), W("WARN"), W("ERROR"), W("DEBUG"),
                       T("Without DEBUG", "Без DEBUG")})
        filter->Append(level);
    filter->SetSelection(6);
    r->Add(filter, 1, wxRIGHT, 10);
    filter->Bind(wxEVT_CHOICE, [this](auto&) { renderLog(); });
    autoScroll = check(p, r, T("Auto-scroll", "Автопрокрутка"), true);
    olderLog = button(p, r, T("Older", "Раньше"), [this] {
        auto end = logEnd ? logEnd : logRows.size();
        if (end > logPageSize)
            logEnd = end - logPageSize;
        showLogPage();
    });
    newerLog = button(p, r, T("Newer", "Позже"), [this] {
        logEnd = logEnd + logPageSize >= logRows.size() ? 0 : logEnd + logPageSize;
        showLogPage();
    });
    logView = new wxTextCtrl(p, wxID_ANY, "", wxDefaultPosition, wxDefaultSize,
                             wxTE_READONLY | wxTE_MULTILINE | wxTE_DONTWRAP);
    z->Add(logView, 1, wxEXPAND | wxTOP | wxBOTTOM, 5);
    r = row(z);
    button(
        p, r, T("Clear", "Очистить"),
        [this] {
            flushDebug();
            logRows.clear();
            history.clear();
            renderLog();
            if (!demo)
                try {
                    clearLogs(logPath());
                } catch (...) {
                    tell(T("File in use", "Файл занят"));
                }
        },
        1);
    button(p, r, T("Copy", "Копировать"), [this] { copy(W(logText())); }, 1);
    button(p, r, T("Save to file", "Сохранить"), [this] { writeFile(false); }, 1);
    updatePanel = new wxPanel(root);
    updatePanel->SetBackgroundColour("#12344A");
    auto banner = new wxBoxSizer(wxHORIZONTAL);
    auto padding = new wxBoxSizer(wxVERTICAL);
    padding->Add(banner, 0, wxEXPAND | wxTOP | wxBOTTOM, FromDIP(3));
    updatePanel->SetSizer(padding);
    banner->AddSpacer(FromDIP(8));
    updateLabel = label(updatePanel, banner, " ", true, 1);
    updateLabel->SetBackgroundColour(updatePanel->GetBackgroundColour());
    updateLabel->SetForegroundColour(*wxWHITE);
    reviewUpdate = button(updatePanel, banner, T("Update", "Обновить"), [this] { updates(true); });
    outer->Add(updatePanel, 0, wxEXPAND | wxLEFT | wxRIGHT | wxTOP, 8);
    r = row(outer);
    r->AddSpacer(8);
    footer = label(root, r, " ", false, 1);
    showUpdateStatus();
    book->Bind(wxEVT_NOTEBOOK_PAGE_CHANGED, [this](wxBookCtrlEvent& e) {
        if (e.GetSelection() == 4)
            renderLog();
        if (e.GetSelection() == 2) {
            selectedCarrier = 0;
            renderUsage();
        }
        usagePending = e.GetSelection() == 2 && (!historyJob.valid() || historyStop->load());
        if (usagePending && !dispatchUsage())
            refreshView();
        e.Skip();
    });
    renderLog();
    Thaw();
}
} // namespace quota
