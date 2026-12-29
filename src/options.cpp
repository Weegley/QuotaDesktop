#include "ui.h"
#include "platform.h"

#include <wx/wx.h>
#include <wx/clrpicker.h>
#include <wx/notebook.h>
#include <wx/scrolwin.h>
#include <wx/spinctrl.h>
#include <algorithm>

namespace quota {
namespace {

class SettingsPage : public wxScrolledWindow {
public:
    SettingsPage(wxNotebook* book, const wxString& title)
        : wxScrolledWindow(book, wxID_ANY, wxDefaultPosition, wxDefaultSize, wxVSCROLL),
          body(new wxBoxSizer(wxVERTICAL)), gap(FromDIP(7)) {
        auto* outer = new wxBoxSizer(wxVERTICAL);
        outer->Add(body, 1, wxEXPAND | wxALL, FromDIP(14));
        SetSizer(outer);
        SetScrollRate(0, FromDIP(12));
        book->AddPage(this, title);
    }

    void note(const wxString& label) {
        auto* text = new wxStaticText(this, wxID_ANY, label);
        text->Wrap(FromDIP(425));
        body->Add(text, 0, wxBOTTOM, gap);
    }

    wxCheckBox* check(const wxString& label, bool value) {
        auto* box = new wxCheckBox(this, wxID_ANY, label);
        box->SetValue(value);
        body->Add(box, 0, wxBOTTOM, gap);
        return box;
    }

    wxChoice* select(const wxString& label, std::initializer_list<wxString> items, int index) {
        auto* field = new wxChoice(this, wxID_ANY);
        for (const auto& item : items)
            field->Append(item);
        field->SetSelection(index);
        field->SetMinSize(FromDIP(wxSize(175, -1)));
        row(label, field);
        return field;
    }

    wxSpinCtrl* number(const wxString& label, int value, int low, int high) {
        auto* field = new wxSpinCtrl(this, wxID_ANY, wxEmptyString, wxDefaultPosition, FromDIP(wxSize(112, -1)),
                                     wxSP_ARROW_KEYS, low, high, std::clamp(value, low, high));
        row(label, field);
        return field;
    }

    void row(const wxString& label, wxWindow* field) {
        auto* line = new wxBoxSizer(wxHORIZONTAL);
        line->Add(new wxStaticText(this, wxID_ANY, label), 0, wxALIGN_CENTER_VERTICAL | wxRIGHT, gap);
        line->AddStretchSpacer(1);
        line->Add(field, 0, wxALIGN_CENTER_VERTICAL);
        body->Add(line, 0, wxEXPAND | wxBOTTOM, gap);
    }

    wxBoxSizer* body;
    int gap;
};

void editWhitelist(wxWindow* parent, Whitelist& entries, const std::vector<Device>& devices, const auto& t) {
    wxDialog dialog(parent, wxID_ANY, t("Whitelist", "Белый список"), wxDefaultPosition, wxDefaultSize,
                    wxDEFAULT_DIALOG_STYLE | wxRESIZE_BORDER);
    auto* layout = new wxBoxSizer(wxVERTICAL);
    const int gap = dialog.FromDIP(10);
    auto* table = new wxListCtrl(&dialog, wxID_ANY, wxDefaultPosition, dialog.FromDIP(wxSize(455, 210)),
                                 wxLC_REPORT | wxLC_SINGLE_SEL | wxLC_HRULES);
    const auto ipLabel = t("IP address", "IP-адрес");
    const auto descriptionLabel = t("Description", "Описание");
    table->AppendColumn(ipLabel, wxLIST_FORMAT_LEFT, dialog.FromDIP(190));
    table->AppendColumn(descriptionLabel, wxLIST_FORMAT_LEFT, dialog.FromDIP(235));
    layout->Add(table, 1, wxEXPAND | wxALL, gap);
    auto* actions = new wxBoxSizer(wxHORIZONTAL);
    layout->Add(actions, 0, wxEXPAND | wxLEFT | wxRIGHT, gap);
    auto* add = new wxButton(&dialog, wxID_ANY, t("Add", "Добавить"));
    auto* edit = new wxButton(&dialog, wxID_ANY, t("Edit", "Изменить"));
    auto* remove = new wxButton(&dialog, wxID_ANY, t("Delete", "Удалить"));
    for (auto* action : {add, edit, remove})
        actions->Add(action, 1, wxRIGHT, gap);
    auto* pick =
        new wxButton(&dialog, wxID_ANY, t("Choose from connected devices", "Выбрать из подключённых устройств"));
    layout->Add(pick, 0, wxEXPAND | wxALL, gap);
    auto finish = [&](wxDialog& window, wxSizer* body) {
        auto* buttons = new wxStdDialogButtonSizer();
        auto* ok = new wxButton(&window, wxID_OK, "OK");
        buttons->AddButton(ok);
        buttons->AddButton(new wxButton(&window, wxID_CANCEL, t("Cancel", "Отмена")));
        buttons->Realize();
        ok->SetDefault();
        body->Add(buttons, 0, wxEXPAND | wxLEFT | wxRIGHT | wxBOTTOM, gap);
        window.SetSizerAndFit(body);
        window.CentreOnParent();
    };
    finish(dialog, layout);
    auto draft = entries;
    wxArrayString connected;
    auto selected = [&] {
        const long index = table->GetNextItem(-1, wxLIST_NEXT_ALL, wxLIST_STATE_SELECTED);
        return index < 0 ? std::string{} : S(table->GetItemText(index));
    };
    auto refresh = [&](const std::string& focus = {}) {
        table->DeleteAllItems();
        for (const auto& [ip, description] : draft) {
            const long index = table->InsertItem(table->GetItemCount(), W(ip));
            table->SetItem(index, 1, W(description));
            if (ip == focus) {
                table->SetItemState(index, wxLIST_STATE_SELECTED, wxLIST_STATE_SELECTED);
                table->EnsureVisible(index);
            }
        }
        connected.Clear();
        for (const auto& device : devices) {
            const auto ip = normalizeIp(device.ip);
            if (!ip.empty() && !draft.contains(ip) && connected.Index(W(ip)) == wxNOT_FOUND)
                connected.Add(W(ip));
        }
        pick->Enable(!connected.empty());
        edit->Enable(!focus.empty());
        remove->Enable(!focus.empty());
    };
    auto selectionChanged = [&](wxListEvent&) {
        const bool active = table->GetSelectedItemCount() != 0;
        edit->Enable(active);
        remove->Enable(active);
    };
    table->Bind(wxEVT_LIST_ITEM_SELECTED, selectionChanged);
    table->Bind(wxEVT_LIST_ITEM_DESELECTED, selectionChanged);
    remove->Bind(wxEVT_BUTTON, [&](wxCommandEvent&) {
        draft.erase(selected());
        refresh();
    });
    auto entry = [&](const std::string& original, bool choose) {
        wxDialog form(&dialog, wxID_ANY,
                      original.empty() ? t("Add to whitelist", "Добавить в белый список")
                                       : t("Edit entry", "Изменить запись"));
        auto* body = new wxBoxSizer(wxVERTICAL);
        body->Add(new wxStaticText(&form, wxID_ANY, ipLabel), 0, wxALL, gap);
        auto* address =
            new wxComboBox(&form, wxID_ANY, W(original), wxDefaultPosition, form.FromDIP(wxSize(360, -1)),
                           connected, choose ? wxCB_READONLY : wxCB_DROPDOWN);
        if (choose)
            address->SetSelection(0);
        body->Add(address, 0, wxEXPAND | wxLEFT | wxRIGHT, gap);
        body->Add(new wxStaticText(&form, wxID_ANY, t("Description (optional)", "Описание (необязательно)")), 0,
                  wxALL, gap);
        auto* description = new wxTextCtrl(&form, wxID_ANY, original.empty() ? wxString{} : W(draft.at(original)));
        description->SetMaxLength(256);
        body->Add(description, 0, wxEXPAND | wxLEFT | wxRIGHT | wxBOTTOM, gap);
        finish(form, body);
        while (form.ShowModal() == wxID_OK) {
            const auto ip = normalizeIp(S(address->GetValue().Trim().Trim(false)));
            if (ip.empty() || (ip != original && draft.contains(ip))) {
                wxMessageBox(ip.empty()
                                 ? t("Enter an IPv4 or IPv6 address.", "Введите адрес IPv4 или IPv6.")
                                 : t("This IP address is already listed.", "Этот IP-адрес уже есть в списке."),
                             form.GetTitle(), wxOK | wxICON_WARNING, &dialog);
                continue;
            }
            draft.erase(original);
            draft.emplace(ip, S(description->GetValue().Trim().Trim(false)));
            refresh(ip);
            break;
        }
    };
    add->Bind(wxEVT_BUTTON, [&](wxCommandEvent&) { entry({}, false); });
    pick->Bind(wxEVT_BUTTON, [&](wxCommandEvent&) { entry({}, true); });
    edit->Bind(wxEVT_BUTTON, [&](wxCommandEvent&) { entry(selected(), false); });
    table->Bind(wxEVT_LIST_ITEM_ACTIVATED, [&](wxListEvent&) { entry(selected(), false); });
    refresh();
    if (showResizable(dialog, "whitelist") == wxID_OK)
        entries = std::move(draft);
}

} // namespace

bool Frame::profileDialog(ProfileAction action) {
    const bool duplicate = action == ProfileAction::Copy;
    const bool edit = action == ProfileAction::Edit;
    if (!ready())
        return false;
    if (!edit && prefs.profiles.size() >= 100) {
        tell(T("Profile limit reached", "Достигнут лимит профилей"));
        return false;
    }
    auto exists = [&](const wxString& name) {
        return std::any_of(prefs.profiles.begin(), prefs.profiles.end(), [&](const Profile& f) {
            return (!edit || &f != &profile()) && W(f.name).CmpNoCase(name) == 0;
        });
    };
    wxDialog dialog(this, wxID_ANY,
                    edit        ? T("Edit profile", "Изменить профиль")
                    : duplicate ? T("Copy profile", "Копировать профиль")
                                : T("New profile", "Новый профиль"));
    auto layout = new wxBoxSizer(wxVERTICAL);
    dialog.SetSizer(layout);
    auto tabs = new wxNotebook(&dialog, wxID_ANY);
    layout->Add(tabs, 1, wxEXPAND | wxALL, FromDIP(10));
    auto accountPage = new SettingsPage(tabs, T("Profile", "Профиль"));
    auto body = accountPage->body;
    const Profile initial = (edit || duplicate) ? profile() : Profile{};
    const int gap = FromDIP(6);
    auto note = [&](wxString text) {
        auto label = new wxStaticText(accountPage, wxID_ANY, "");
        label->SetLabelText(text);
        label->Wrap(FromDIP(410));
        body->Add(label, 0, wxLEFT | wxRIGHT | wxTOP, gap);
    };
    wxString suggested = edit ? W(profile().name) : wxString();
    if (duplicate) {
        auto base = W(profile().name) + T(" - Copy", " — копия");
        suggested = base;
        for (int i = 2; exists(suggested); ++i)
            suggested = base + wxString::Format(" %d", i);
    }
    note(T("Profile name", "Название профиля"));
    auto name = new wxTextCtrl(accountPage, wxID_ANY, suggested, wxDefaultPosition, FromDIP(wxSize(365, -1)));
    name->SelectAll();
    body->Add(name, 0, wxEXPAND | wxLEFT | wxRIGHT | wxTOP, gap);
    auto field = [&](wxString label, wxString text, long style = 0) {
        note(label);
        auto* ctrl =
            new wxTextCtrl(accountPage, wxID_ANY, text, wxDefaultPosition, FromDIP(wxSize(365, -1)), style);
        body->Add(ctrl, 0, wxEXPAND | wxLEFT | wxRIGHT | wxTOP, gap);
        return ctrl;
    };
    // A copy inherits only the saved account, never an unfinished login.
    const bool hasDraft = edit && initial.draft.active;
    const auto& initialLogin = hasDraft ? initial.draft.username : initial.username;
    const auto draftLogin = S(W(initialLogin).Trim().Trim(false));
    auto server = field(T("Server", "Сервер"), W(hasDraft ? initial.draft.server : initial.server));
    auto login = field(T("Login", "Логин"), W(initialLogin));
    auto password = field(T("Local sign-in password", "Пароль для входа в приложении"), "", wxTE_PASSWORD);
    auto* actions = new wxBoxSizer(wxHORIZONTAL);
    auto* show = new wxButton(accountPage, wxID_ANY, T("Show", "Показать"));
    auto* forget = new wxButton(accountPage, wxID_ANY, T("Forget password", "Забыть пароль"));
    actions->Add(show, 0, wxRIGHT, gap);
    actions->Add(forget);
    body->Add(actions, 0, wxLEFT | wxRIGHT | wxTOP, gap);
    auto saveCredentials =
        new wxCheckBox(accountPage, wxID_ANY, T("Remember credentials", "Сохранить данные входа"));
    saveCredentials->SetValue(initial.remember);
    body->Add(saveCredentials, 0, wxLEFT | wxRIGHT | wxTOP, gap);
    const bool draftPassword = hasDraft && !initial.draft.protectedPassword.empty();
    bool forgotten = false;
    auto maskPassword = [&](bool mask) {
        SendMessageW(HWND(password->GetHandle()), EM_SETPASSWORDCHAR, mask ? 0x25cf : 0, 0);
        show->SetLabel(mask ? T("Show", "Показать") : T("Hide", "Скрыть"));
        password->Refresh();
    };
    auto refreshPassword = [&] {
        const bool stored = !forgotten && (draftPassword || !initial.encrypted.empty());
        const auto currentLogin = S(login->GetValue().Trim().Trim(false));
        const bool retain = draftPassword ? currentLogin == draftLogin
                                          : saveCredentials->GetValue() && currentLogin == initial.username;
        password->SetHint(stored && retain ? T("Leave blank to keep the password",
                                               "Оставьте пустым, чтобы сохранить прежний пароль")
                                           : wxString{});
        forget->Enable(stored || !password->IsEmpty());
        show->Enable(!password->IsEmpty());
        if (password->IsEmpty())
            maskPassword(true);
    };
    refreshPassword();
    for (auto* control : {login, password})
        control->Bind(wxEVT_TEXT, [&](wxCommandEvent&) { refreshPassword(); });
    saveCredentials->Bind(wxEVT_CHECKBOX, [&](wxCommandEvent&) { refreshPassword(); });
    show->Bind(wxEVT_BUTTON, [&](wxCommandEvent&) {
        maskPassword(SendMessageW(HWND(password->GetHandle()), EM_GETPASSWORDCHAR, 0, 0) == 0);
    });
    forget->Bind(wxEVT_BUTTON, [&](wxCommandEvent&) {
        if (wxMessageBox(T("Remove the password from this profile when you click OK?",
                           "Удалить пароль из этого профиля при нажатии ОК?"),
                         dialog.GetTitle(), wxYES_NO | wxNO_DEFAULT | wxICON_WARNING, &dialog) != wxYES)
            return;
        forgotten = true;
        password->ChangeValue("");
        refreshPassword();
    });
    auto* network = new SettingsPage(tabs, T("Network", "Сеть"));
    const auto interfaces = demo ? std::vector<Adapter>{{"demo", "Wi-Fi", "192.0.2.2", "Demo", true},
                                                        {"lan", "Ethernet", "192.0.2.3", "", false, true}}
                                 : adapters();
    auto* adapter = network->select(T("Network adapter", "Сетевой адаптер"), {T("Automatic", "Автоматически")}, 0);
    adapter->SetMinSize(network->FromDIP(wxSize(260, -1)));
    std::vector<std::string> ids{""};
    for (const auto& item : interfaces) {
        auto label = wxString::FromUTF8(item.name);
        if (!item.ip.empty())
            label += "  (" + wxString::FromUTF8(item.ip) + ")";
        adapter->Append(label);
        ids.push_back(item.id);
        if (item.id == initial.adapter)
            adapter->SetSelection(int(ids.size() - 1));
    }
    if (!initial.adapter.empty() && adapter->GetSelection() == 0) {
        ids.push_back(initial.adapter);
        adapter->Append(T("Saved adapter unavailable", "Адаптер недоступен"));
        adapter->SetSelection(int(ids.size() - 1));
    }
    auto* wifi = network->select(T("Wi-Fi network", "Сеть Wi-Fi"), {""}, 0);
    wifi->SetMinSize(network->FromDIP(wxSize(260, -1)));
    auto* keep =
        network->check(T("Maintain the Wi-Fi connection", "Поддерживать подключение к Wi-Fi"), initial.keepWifi);
    network->note(T("Choose a Wi-Fi adapter and a saved network to reconnect after a loss of signal. "
                    "Quota Desktop will not switch away from another network.",
                    "Для восстановления связи после потери сигнала выберите адаптер Wi-Fi и сохранённую сеть. "
                    "Quota Desktop не переключит компьютер с другой сети."));
    network->note(T("Location access is not required. To reconnect, Quota Desktop uses a saved Windows "
                    "profile for this adapter without scanning nearby networks.",
                    "Геолокация не требуется. Для восстановления связи используется сохранённый профиль "
                    "Windows на этом адаптере. Приложение не сканирует соседние сети."));
    auto* reload = new wxButton(network, wxID_ANY, T("Refresh saved networks", "Обновить список сетей"));
    network->body->Add(reload, 0, wxBOTTOM, network->gap);
    auto* status = new wxStaticText(network, wxID_ANY, "");
    network->body->Add(status, 0, wxEXPAND | wxBOTTOM, network->gap);
    auto* disableKeepAlive =
        network->check(T("Disable HTTP Keep-Alive", "Отключить HTTP Keep-Alive"), initial.disableKeepAlive);
    network->note(T("Open a new connection for each HTTP request if the server drops reused connections. "
                    "This setting is independent of Keep session alive.",
                    "Открывать новое соединение для каждого HTTP-запроса, если сервер разрывает соединения при "
                    "повторном использовании. Эта настройка не зависит от параметра «Поддерживать сессию»."));
    std::vector<std::string> names;
    auto selectedId = [&]() -> const std::string& { return ids.at(adapter->GetSelection()); };
    auto wirelessAdapter = [&] {
        return std::any_of(interfaces.begin(), interfaces.end(), [&](const Adapter& a) {
            return a.wifi && (selectedId().empty() || a.id == selectedId());
        });
    };
    auto refreshKeep = [&] {
        bool canKeep = !selectedId().empty() && wifi->GetSelection() > 0 && wirelessAdapter();
        keep->Enable(canKeep);
        if (!canKeep && (selectedId() != initial.adapter || wifi->GetSelection() == 0))
            keep->SetValue(false);
    };
    auto refreshNetworks = [&](const std::string& selected) {
        const auto& id = selectedId();
        bool supported = wirelessAdapter();
        WifiProfiles saved;
        if (supported) {
            if (demo)
                saved.names = {"Demo"};
            else
                saved = wifiProfiles(id);
        }
        auto& choices = saved.names;
        wifi->Clear();
        wifi->Append(T("Any network", "Любая сеть"));
        names = {""};
        int choice = 0;
        for (const auto& name : choices) {
            names.push_back(name);
            wifi->Append(wxString::FromUTF8(name));
            if (name == selected)
                choice = int(names.size() - 1);
        }
        if (!selected.empty() && !choice) {
            names.push_back(selected);
            wifi->Append(wxString::FromUTF8(selected) + T(" (unavailable)", " (недоступна)"));
            choice = int(names.size() - 1);
        }
        wifi->SetSelection(choice);
        wifi->Enable(supported || choice != 0);
        reload->Enable(supported);
        wxString message;
        if (!supported)
            message = T("Select a Wi-Fi adapter.", "Выберите доступный адаптер Wi-Fi.");
        else if (saved.error && choices.empty())
            message = T("Cannot read saved networks. Windows error ",
                        "Не удалось прочитать сохранённые сети. Ошибка Windows ") +
                      wxString::Format("%lu", saved.error);
        else if (choices.empty() && !saved.skipped)
            message =
                T("No saved Wi-Fi networks on this adapter.", "Для этого адаптера нет сохранённых сетей Wi-Fi.");
        else {
            message = T("Saved networks found: ", "Найдено сохранённых сетей: ") +
                      wxString::Format("%zu", choices.size());
            if (saved.skipped || saved.error)
                message += T(". Some profiles could not be read.", ". Часть профилей недоступна.");
        }
        status->SetLabelText(message);
        status->Wrap(network->FromDIP(425));
        refreshKeep();
        network->Layout();
        network->FitInside();
    };
    refreshNetworks(initial.ssid);
    reload->Bind(wxEVT_BUTTON, [&](wxCommandEvent&) {
        auto current = names.at(wifi->GetSelection());
        refreshNetworks(current);
    });
    adapter->Bind(wxEVT_CHOICE, [&](wxCommandEvent&) {
        refreshNetworks(selectedId() == initial.adapter ? initial.ssid : std::string{});
    });
    wifi->Bind(wxEVT_CHOICE, [&](wxCommandEvent&) { refreshKeep(); });
    auto* automation = new SettingsPage(tabs, T("Automation", "Автоматика"));
    auto* autoLogin = automation->check(T("Auto login", "Автовход"), initial.automation.autoLogin);
    auto* autoConnect = automation->check(T("Auto connect", "Автоподключение"), initial.automation.autoConnect);
    auto* keepAlive =
        automation->check(T("Keep session alive", "Поддерживать сессию"), initial.automation.keepAlive);
    auto* autoReconnect =
        automation->check(T("Auto reconnect", "Восстанавливать связь"), initial.automation.autoReconnect);
    automation->note(T("These settings apply only to this profile. Auto login requires saved credentials and a "
                       "successful manual sign-in.",
                       "Эти настройки действуют только для этого профиля. Для автовхода сохраните данные входа и "
                       "один раз успешно войдите вручную."));
    const auto& flags = initial.flags;
    auto* sessionPage = new SettingsPage(tabs, T("Session", "Сессия"));
    auto* afterServer = sessionPage->check(
        T("Reconnect after server disconnect", "Переподключаться после отключения сервером"), flags.afterServer);
    auto* afterReset = sessionPage->check(
        T("Resume after quota reset", "Возобновлять подключение после сброса квоты"), flags.afterReset);
    auto* stop = sessionPage->check(
        T("Disconnect when free quota reaches the reserve", "Отключаться при достижении резерва бесплатной квоты"),
        flags.protectWallet);
    auto* reserve = sessionPage->number(T("Free quota reserve, MB", "Резерв бесплатной квоты, МБ"),
                                        flags.reserveMB, 0, 2147483647);
    reserve->Enable(stop->GetValue());
    stop->Bind(wxEVT_CHECKBOX, [&](wxCommandEvent&) { reserve->Enable(stop->GetValue()); });
    auto* warning = sessionPage->number(T("Low quota alert, MB", "Предупреждать при остатке, МБ"), initial.warning,
                                        0, 2147483647);
    auto* renewLead = sessionPage->number(T("Renew before expiry, seconds", "Запас времени для продления, с"),
                                          flags.renewBefore, 5, 3600);
    auto* pollInterval = sessionPage->number(T("Session check interval, seconds", "Интервал проверки сессии, с"),
                                             flags.pollSeconds, 5, 120);
    sessionPage->note(
        T("Quota can run out between checks. A reserve reduces the risk of charges to your wallet.",
          "Квота может закончиться между проверками. Резерв снижает риск списания денег с кошелька."));

    if (duplicate)
        note(T("Copies the saved account and settings. Confirm the server on first login. Changing the adapter "
               "clears the Wi-Fi binding.",
               "Копируются сохранённые данные входа и настройки. При первом входе подтвердите сервер. Смена "
               "адаптера снимет привязку к сети Wi-Fi."));
    if (edit)
        note(T("Editing credentials here does not change your password on the server. Changing the adapter clears "
               "the Wi-Fi binding.",
               "Здесь меняются только локальные данные входа. При смене адаптера привязка к сети Wi-Fi будет "
               "снята."));
    auto buttons = new wxStdDialogButtonSizer();
    auto accept = new wxButton(&dialog, wxID_OK, "OK");
    accept->SetDefault();
    buttons->AddButton(accept);
    buttons->AddButton(new wxButton(&dialog, wxID_CANCEL, T("Cancel", "Отмена")));
    buttons->Realize();
    layout->Add(buttons, 0, wxALIGN_RIGHT | wxALL, gap);
    auto size = FromDIP(wxSize(530, 525));
    size.SetHeight(std::min(size.GetHeight(), wxGetClientDisplayRect().GetHeight() - FromDIP(12)));
    dialog.SetSize(size);
    dialog.CentreOnParent();
    while (dialog.ShowModal() == wxID_OK) {
        if (!ready())
            continue;
        auto title = name->GetValue().Trim().Trim(false);
        if (title.empty() || exists(title)) {
            tell(T("Enter a unique profile name", "Укажите уникальное название профиля"));
            continue;
        }
        auto addressText = S(server->GetValue().Trim().Trim(false));
        auto userText = S(login->GetValue().Trim().Trim(false));
        if (addressText.empty()) {
            tell(T("Enter a server address", "Введите адрес сервера"));
            continue;
        }
        auto fresh = edit ? profile() : duplicate ? copyProfile(profile(), S(title)) : Profile{};
        auto selected = selectedId();
        const bool loginChanged = userText != fresh.username;
        const bool identity = addressText != fresh.server || loginChanged;
        const auto selectedSsid = names.at(wifi->GetSelection());
        const bool rebind = selected != fresh.adapter || selectedSsid != fresh.ssid;
        if (rebind)
            fresh.autoMeter = false;
        const bool entered = !password->IsEmpty();
        const bool retainDraft = !forgotten && draftPassword && userText == draftLogin;
        const bool clearForLogin =
            draftPassword ? userText != draftLogin : loginChanged && !fresh.encrypted.empty();
        if (!forgotten && !entered && clearForLogin && saveCredentials->GetValue()) {
            if (!ask(T("The old password cannot be reused with a different login. Clear it?",
                       "При смене логина прежний пароль не переносится. Очистить его?")))
                continue;
            if (!ready())
                continue;
        }
        fresh.name = S(title);
        fresh.remember = saveCredentials->GetValue();
        fresh.setAccount(addressText, userText);
        fresh.draft = {};
        if (forgotten || clearForLogin)
            fresh.encrypted.clear();
        if (entered || retainDraft) {
            try {
                auto encrypted = entered ? protect(S(password->GetValue())) : initial.draft.protectedPassword;
                if (fresh.remember)
                    fresh.encrypted = demo ? "mock" : std::move(encrypted);
                else
                    fresh.draft = {true, addressText, userText, std::move(encrypted)};
            } catch (...) {
                tell(T("Cannot save this password", "Не удалось сохранить пароль"));
                continue;
            }
        }
        const bool newPassword = entered || (retainDraft && fresh.remember);
        fresh.adapter = selected;
        fresh.ssid = selectedSsid;
        if (!demo && keep->GetValue() && (!fresh.keepWifi || rebind))
            resumeWifi(selected, selectedSsid);
        fresh.keepWifi = keep->GetValue();
        fresh.disableKeepAlive = disableKeepAlive->GetValue();
        fresh.automation = {autoLogin->GetValue(), autoConnect->GetValue(), keepAlive->GetValue(),
                            autoReconnect->GetValue()};
        fresh.flags.afterServer = afterServer->GetValue();
        fresh.flags.afterReset = afterReset->GetValue();
        fresh.flags.protectWallet = stop->GetValue();
        fresh.flags.reserveMB = reserve->GetValue();
        fresh.flags.renewBefore = renewLead->GetValue();
        fresh.flags.pollSeconds = pollInterval->GetValue();
        fresh.warning = warning->GetValue();
        const bool verify = identity || rebind || newPassword;
        if (verify) {
            fresh.verifiedAccountKey.clear();
            fresh.trusted.clear();
            fresh.network.clear();
        }
        if (edit) {
            refreshPending = true;
            fresh.loggedOut = profile().loggedOut || identity || newPassword;
            profile() = std::move(fresh);
        } else {
            prefs.profiles.push_back(std::move(fresh));
            prefs.active = int(prefs.profiles.size() - 1);
        }
        if (edit && !verify) {
            bindProfileFields();
            refreshView();
            save();
        } else
            loadProfile();
        return true;
    }
    return false;
}

bool editOptions(wxWindow* parent, Preferences& p, bool russian, SettingsUpdates& update, int page) {
    const auto t = [russian](const char* en, const char* ru) { return wxString::FromUTF8(russian ? ru : en); };

    wxDialog dialog(parent, wxID_ANY, t("General settings", "Общие настройки"), wxDefaultPosition, wxDefaultSize,
                    wxDEFAULT_DIALOG_STYLE | wxRESIZE_BORDER);
    auto* layout = new wxBoxSizer(wxVERTICAL);
    auto* tabs = new wxNotebook(&dialog, wxID_ANY);
    layout->Add(tabs, 1, wxEXPAND | wxALL, dialog.FromDIP(10));

    auto* general = new SettingsPage(tabs, t("General", "Общие"));
    auto* language = general->select(
        t("Language", "Язык"), {t("System default", "Как в Windows"), "English", wxString::FromUTF8("Русский")},
        p.language);
    auto* units = general->select(t("Traffic units", "Единицы трафика"),
                                  {t("Automatic", "Автоматически"), t("MB", "МБ"), t("GB", "ГБ")}, p.unit);
    constexpr int intervals[]{0, 1, 7, 30};
    auto* updates = general->select(t("Check for updates", "Проверка обновлений"),
                                    {t("Manually", "Вручную"), t("Daily", "Ежедневно"), t("Weekly", "Еженедельно"),
                                     t("Every 30 days", "Каждые 30 дней")},
                                    p.frequency == 0    ? 0
                                    : p.frequency == 7  ? 2
                                    : p.frequency == 30 ? 3
                                                        : 1);
    auto* updateRow = new wxBoxSizer(wxHORIZONTAL);
    general->body->Add(updateRow, 0, wxEXPAND | wxBOTTOM, general->gap);
    auto* result = label(general, updateRow, "", false, 1);
    if (IsNewerVersion(p.availableVersion, QUOTA_VERSION))
        result->SetLabel(t("Available  v", "Доступна версия  v") + W(p.availableVersion));
    else if (p.checked)
        result->SetLabel(t("Up to date", "Установлена актуальная версия"));
    auto* install = new wxButton(general, wxID_ANY, t("Update", "Обновить"));
    updateRow->Add(install, 0, wxRIGHT, general->gap);
    install->Hide();
    auto* checkNow = new wxButton(general, wxID_ANY, t("Check now", "Проверить сейчас"));
    checkNow->Enable(bool(update.check));
    updateRow->Add(checkNow);
    wxTimer poll(&dialog);
    general->body->AddSpacer(general->gap);
    auto* startup =
        general->check(t("Start when I sign in to Windows", "Запускать при входе в Windows"), p.startup);
    auto* hidden = general->check(t("Start minimized", "Запускать свёрнутым"), p.startHidden);
    auto* minimizeToTray = general->check(t("Minimize to tray", "Сворачивать в трей"), p.minimizeToTray);
    auto* closeToTray = general->check(t("Close to tray", "Закрывать в трей"), p.closeToTray);
    auto* logfile =
        general->check(t("Save the application log", "Сохранять журнал программы"), p.logFile);
    general->note(t("Up to three daily logs (UTC) in %LOCALAPPDATA%\\QuotaDesktop.",
                    "До трёх суточных журналов (UTC) в %LOCALAPPDATA%\\QuotaDesktop."));

    auto* autoProfile = general->check(t("All profiles: switch automatically, prefer Ethernet",
                                         "Все профили: переключать автоматически, приоритет LAN"),
                                       p.autoProfile);
    auto* disconnectOnSleep = general->check(
        t("Disconnect when entering sleep mode", "Отключаться при переходе в спящий режим"), p.disconnectOnSleep);
    disconnectOnSleep->SetToolTip(
        t("The app will try to disconnect before Windows sleeps. If the connection was active, it will try to "
          "restore it after wake-up.",
          "Программа попытается отключиться до перехода Windows в спящий режим. Если подключение было активно, "
          "после пробуждения программа попытается его восстановить."));
    general->body->AddSpacer(general->gap);
    auto* logRow = row(general->body);
    auto* trafficLog =
        check(general, logRow, t("Log traffic usage", "Вести журнал расхода трафика"), p.trafficLog);
    button(general, logRow, t("Open log folder", "Открыть папку журналов"), [&] {
        try {
            const auto folder = trafficLogDirectory();
            std::filesystem::create_directories(folder);
            if (wxLaunchDefaultApplication(folder.wstring()))
                return;
        } catch (const std::exception&) {
        }
        wxMessageBox(t("Could not open the traffic log folder.", "Не удалось открыть папку журналов трафика."),
                     dialog.GetTitle(), wxOK | wxICON_WARNING, &dialog);
    });
    general->note(t("Daily CSV files (UTC) are kept for 31 days in %LOCALAPPDATA%\\QuotaDesktop\\TrafficLogs.",
                    "Суточные CSV-файлы (UTC) хранятся 31 день в %LOCALAPPDATA%\\QuotaDesktop\\TrafficLogs."));
    button(general, row(general->body),
           t("Application collector • Task Scheduler…", "Сборщик трафика • Планировщик заданий…"),
           [&] { if (update.collectorSettings) update.collectorSettings(&dialog); })
        ->Enable(bool(update.collectorSettings));
    auto* deviceRow = row(general->body);
    auto* notifyDevices =
        check(general, deviceRow, t("Notify when new devices connect", "Уведомлять о подключении новых устройств"),
              p.notifyDevices);
    const auto savedList = p.whitelists.find(update.accountKey);
    const Whitelist initialList = savedList == p.whitelists.end() ? Whitelist{} : savedList->second;
    auto whitelist = initialList;
    auto* manage = button(general, deviceRow, t("Whitelist", "Белый список"),
                          [&] { editWhitelist(&dialog, whitelist, update.devices, t); });
    manage->Enable(!update.accountKey.empty());
    general->note(
        t("Device alerts are independent of other notifications. The whitelist applies to the current account.",
          "Уведомления об устройствах работают независимо от других уведомлений. Белый список действует для "
          "текущей учётной записи."));
    if (update.accountKey.empty())
        general->note(t("Sign in to manage the whitelist.", "Войдите в аккаунт для управления белым списком."));
    auto* tray = new SettingsPage(tabs, t("Tray", "Трей"));
    auto* icon = tray->select(t("Tray icon", "Значок в трее"),
                              {t("Application icon", "Значок приложения"), t("Quota left, %", "Остаток квоты, %"),
                               t("Session minutes", "Минуты сессии"), t("Color indicator", "Цветовой индикатор")},
                              p.tray);
    tray->note(t("Choose the colors and upper limits of each range of remaining free quota.",
                 "Задайте цвета и верхние границы диапазонов остатка бесплатной квоты."));
    std::array<wxSpinCtrl*, 3> limits{};
    std::array<wxColourPickerCtrl*, 4> colors{};
    const Preferences defaults;
    for (int i = 0; i < 4; ++i) {
        auto* line = new wxBoxSizer(wxHORIZONTAL);
        line->Add(new wxStaticText(tray, wxID_ANY,
                                   i < 3 ? t("Up to", "До") : t("Above the last limit", "Выше последней границы")),
                  0, wxALIGN_CENTER_VERTICAL);
        if (i < 3) {
            limits[i] =
                new wxSpinCtrl(tray, wxID_ANY, wxEmptyString, wxDefaultPosition, tray->FromDIP(wxSize(74, -1)),
                               wxSP_ARROW_KEYS, 1, 99, std::clamp(p.thresholds[i], 1, 99));
            line->Add(limits[i], 0, wxLEFT | wxRIGHT | wxALIGN_CENTER_VERTICAL, tray->gap);
            line->Add(new wxStaticText(tray, wxID_ANY, "%"), 0, wxALIGN_CENTER_VERTICAL);
        }
        line->AddStretchSpacer();
        wxColour color(wxString::FromUTF8(p.colors[i]));
        if (!color.IsOk())
            color.Set(wxString::FromUTF8(defaults.colors[i]));
        colors[i] = new wxColourPickerCtrl(tray, wxID_ANY, color, wxDefaultPosition,
                                           tray->FromDIP(wxSize(106, -1)), wxCLRP_SHOW_LABEL);
        line->Add(colors[i], 0, wxALIGN_CENTER_VERTICAL);
        tray->body->Add(line, 0, wxEXPAND | wxBOTTOM, tray->gap);
    }
    auto* reset =
        new wxButton(tray, wxID_ANY, t("Restore default colors and ranges", "Вернуть исходные цвета и границы"));
    tray->body->Add(reset, 0, wxTOP, tray->gap);
    reset->Bind(wxEVT_BUTTON, [&](wxCommandEvent&) {
        for (int i = 0; i < 3; ++i)
            limits[i]->SetValue(defaults.thresholds[i]);
        for (int i = 0; i < 4; ++i)
            colors[i]->SetColour(wxString::FromUTF8(defaults.colors[i]));
    });

    auto* alerts = new SettingsPage(tabs, t("Notifications", "Уведомления"));
    auto* notify = alerts->check(t("Show desktop notifications", "Показывать уведомления Windows"), p.notify);
    const wxString events[]{t("Connected", "Подключение"),
                            t("Connection lost", "Потеря связи"),
                            t("Connection restored", "Восстановление связи"),
                            t("Session renewed", "Успешное продление сессии"),
                            t("Session renewal failed", "Ошибка продления сессии"),
                            t("Low quota", "Низкий остаток квоты"),
                            t("Quota exhausted", "Исчерпание квоты"),
                            t("Quota restored", "Восстановление квоты"),
                            t("Login failed", "Ошибка авторизации"),
                            t("Update available", "Доступно обновление программы")};
    std::array<wxCheckBox*, 10> notices{};
    alerts->body->AddSpacer(alerts->gap);
    for (int bit = 0; bit < int(notices.size()); ++bit)
        notices[bit] = alerts->check(events[bit], (p.notifications & (1 << bit)) != 0);
    auto enableNotices = [&] {
        for (auto* n : notices)
            n->Enable(notify->GetValue());
    };
    enableNotices();
    notify->Bind(wxEVT_CHECKBOX, [&](wxCommandEvent&) { enableNotices(); });

    auto* buttons = new wxStdDialogButtonSizer();
    auto* ok = new wxButton(&dialog, wxID_OK, "OK");
    buttons->AddButton(ok);
    buttons->AddButton(new wxButton(&dialog, wxID_CANCEL, t("Cancel", "Отмена")));
    buttons->Realize();
    ok->SetDefault();
    layout->Add(buttons, 0, wxEXPAND | wxLEFT | wxRIGHT | wxBOTTOM, dialog.FromDIP(10));
    dialog.SetSizer(layout);
    dialog.SetMinSize(dialog.FromDIP(wxSize(505, 315)));
    auto size = dialog.FromDIP(wxSize(530, 488));
    size.SetHeight(std::min(size.GetHeight(), wxGetClientDisplayRect().GetHeight() - dialog.FromDIP(12)));
    dialog.SetSize(size);
    dialog.CentreOnParent();

    auto snapshot = [&] {
        std::vector<int> values{language->GetSelection(),  units->GetSelection(),   updates->GetSelection(),
                                startup->GetValue(),       hidden->GetValue(),      minimizeToTray->GetValue(),
                                closeToTray->GetValue(),   logfile->GetValue(),     autoProfile->GetValue(),
                                disconnectOnSleep->GetValue(),
                                icon->GetSelection(),      notify->GetValue(),      trafficLog->GetValue(),
                                notifyDevices->GetValue(), whitelist != initialList};
        for (auto* box : notices)
            values.push_back(box->GetValue());
        for (auto* limit : limits)
            values.push_back(limit->GetValue());
        for (auto* color : colors)
            values.push_back(int(color->GetColour().GetRGB()));
        return values;
    };
    const auto initial = snapshot();
    auto showOffer = [&] {
        if (update.available && update.offer(&dialog, *update.available, tabs->GetSelection(), snapshot() != initial))
            dialog.EndModal(wxID_CANCEL);
    };
    install->Bind(wxEVT_BUTTON, [&](wxCommandEvent&) { showOffer(); });
    auto checkResult = [&](bool start) {
        const auto message = update.check(start);
        const bool pending = message.empty();
        result->SetLabel(pending ? t("Checking…", "Проверка…") : message);
        result->SetToolTip(result->GetLabel());
        install->Show(!pending && update.available.has_value());
        checkNow->Enable(!pending);
        general->Layout();
        if (!pending) {
            poll.Stop();
            showOffer();
        } else if (start)
            poll.Start(150);
    };
    dialog.Bind(
        wxEVT_TIMER,
        [&](wxTimerEvent&) {
            // Defer the update offer until any nested whitelist editor has closed.
            if (dialog.IsEnabled())
                checkResult(false);
        },
        poll.GetId());
    checkNow->Bind(wxEVT_BUTTON, [&](wxCommandEvent&) { checkResult(true); });

    ok->Bind(wxEVT_BUTTON, [&](wxCommandEvent&) {
        if (limits[0]->GetValue() >= limits[1]->GetValue() || limits[1]->GetValue() >= limits[2]->GetValue()) {
            tabs->SetSelection(1);
            limits[0]->SetFocus();
            wxMessageBox(t("Enter three increasing percentages, from 1 to 99.",
                           "Введите три возрастающих процента от 1 до 99."),
                         dialog.GetTitle(), wxOK | wxICON_WARNING, &dialog);
            return;
        }
        Preferences next = p;

        next.autoProfile = autoProfile->GetValue();
        next.disconnectOnSleep = disconnectOnSleep->GetValue();
        next.language = language->GetSelection();
        next.unit = units->GetSelection();
        next.frequency = intervals[updates->GetSelection()];
        next.startup = startup->GetValue();
        next.startHidden = hidden->GetValue();
        next.minimizeToTray = minimizeToTray->GetValue();
        next.closeToTray = closeToTray->GetValue();
        next.logFile = logfile->GetValue();
        next.trafficLog = trafficLog->GetValue();
        next.notifyDevices = notifyDevices->GetValue();
        if (whitelist != initialList) {
            if (whitelist.empty())
                next.whitelists.erase(update.accountKey);
            else
                next.whitelists[update.accountKey] = std::move(whitelist);
        }
        next.tray = icon->GetSelection();
        next.notify = notify->GetValue();
        next.notifications = 0;
        for (int bit = 0; bit < int(notices.size()); ++bit)
            if (notices[bit]->GetValue())
                next.notifications |= 1 << bit;
        for (int i = 0; i < 3; ++i)
            next.thresholds[i] = limits[i]->GetValue();
        for (int i = 0; i < 4; ++i)
            next.colors[i] = colors[i]->GetColour().GetAsString(wxC2S_HTML_SYNTAX).utf8_string();

        p = std::move(next);
        dialog.EndModal(wxID_OK);
    });
    if (page > 0 && size_t(page) < tabs->GetPageCount())
        tabs->ChangeSelection(page);
    return showResizable(dialog, "settings") == wxID_OK;
}

} // namespace quota
