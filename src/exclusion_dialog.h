#pragma once
#include "ui.h"
#include <tlhelp32.h>
#include <wx/choicdlg.h>
#include <wx/filedlg.h>
#include <wx/tokenzr.h>

namespace quota {
inline wxArrayString runningExecutables() {
    wxArrayString names;
    HANDLE snapshot = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snapshot == INVALID_HANDLE_VALUE)
        return names;
    PROCESSENTRY32W entry{};
    entry.dwSize = sizeof(entry);
    if (Process32FirstW(snapshot, &entry)) {
        do {
            wxString name(entry.szExeFile);
            if (name.Lower().EndsWith(".exe") && names.Index(name, false) == wxNOT_FOUND)
                names.Add(name);
        } while (Process32NextW(snapshot, &entry));
    }
    CloseHandle(snapshot);
    std::sort(names.begin(), names.end(), [](const wxString& a, const wxString& b) { return a.CmpNoCase(b) < 0; });
    return names;
}

inline bool sameExclusion(const Exclusion& a, const Exclusion& b) {
    if (a.app != b.app || a.host != b.host || a.family != b.family || a.bits != b.bits)
        return false;
    const int bytes = a.bits / 8;
    if (!std::equal(a.address.begin(), a.address.begin() + bytes, b.address.begin()))
        return false;
    const int partial = a.bits % 8;
    return !partial || ((a.address[bytes] ^ b.address[bytes]) >> (8 - partial)) == 0;
}

inline void addDestination(wxWindow* parent, wxTextCtrl* destinations, bool ru) {
    auto tr = [ru](const char* en, const char* rs) { return W(ru ? rs : en); };
    wxDialog dlg(parent, wxID_ANY, tr("Add destination", "Добавить адрес назначения"));
    auto box = new wxBoxSizer(wxVERTICAL);
    auto body = new wxBoxSizer(wxVERTICAL);
    box->Add(body, 1, wxEXPAND | wxALL, dlg.FromDIP(14));
    auto type = new wxChoice(&dlg, wxID_ANY);
    type->Append(tr("IP address", "IP-адрес"));
    type->Append(tr("Network", "Сеть"));
    type->Append(tr("DNS name", "DNS-имя"));
    type->SetSelection(0);
    body->Add(type, 0, wxEXPAND);
    auto example = new wxStaticText(&dlg, wxID_ANY, "");
    body->Add(example, 0, wxTOP | wxBOTTOM, 6);
    auto address = new wxTextCtrl(&dlg, wxID_ANY, {}, wxDefaultPosition, dlg.FromDIP(wxSize(400, -1)));
    body->Add(address, 0, wxEXPAND);
    address->SetMaxLength(253);
    auto network = row(body);
    label(&dlg, network, tr("Prefix length", "Длина префикса"));
    auto prefix = new wxTextCtrl(&dlg, wxID_ANY, "24", wxDefaultPosition, dlg.FromDIP(wxSize(65, -1)));
    prefix->SetMaxLength(3);
    network->Add(prefix, 0, wxALIGN_CENTER_VERTICAL);
    auto note = new wxStaticText(
        &dlg, wxID_ANY,
        tr("The monitored adapter refreshes the IPs via DNS. All services sharing an IP match.",
           "IP-адреса обновляются через DNS выбранного адаптера. Правило охватит все службы на том же IP."));
    note->Wrap(dlg.FromDIP(400));
    body->Add(note, 0, wxTOP, 4);
    body->Add(dlg.CreateButtonSizer(wxOK | wxCANCEL), 0, wxEXPAND | wxTOP, 12);
    dlg.FindWindow(wxID_OK)->SetLabel(tr("Add", "Добавить"));
    dlg.FindWindow(wxID_CANCEL)->SetLabel(tr("Cancel", "Отмена"));
    dlg.SetSizer(box);
    auto update = [&] {
        bool dns = type->GetSelection() == 2;
        example->SetLabel(dns ? tr("Example: dualog.pc", "Пример: dualog.pc")
                              : tr("Examples: 192.168.1.10, 2001:db8::1", "Примеры: 192.168.1.10, 2001:db8::1"));
        body->Show(network, type->GetSelection() == 1, true);
        note->Show(dns);
        box->Fit(&dlg);
        dlg.Layout();
    };
    type->Bind(wxEVT_CHOICE, [&](wxCommandEvent&) { update(); });
    bool ipv6 = false;
    address->Bind(wxEVT_TEXT, [&](wxCommandEvent&) {
        if (ipv6 != address->GetValue().Contains(":")) {
            ipv6 = !ipv6;
            prefix->ChangeValue(ipv6 ? "64" : "24");
        }
    });
    update();
    dlg.CentreOnParent();
    dlg.Bind(
        wxEVT_BUTTON,
        [&](wxCommandEvent&) {
            auto value = address->GetValue().Trim().Trim(false);
            auto warn = [&](const wxString& message) {
                wxMessageBox(message, dlg.GetTitle(), wxOK | wxICON_WARNING, &dlg);
            };
            try {
                if (value.empty() || value.Contains("@") || value.Contains("/") || value.Contains("\n") ||
                    value.Contains("\r"))
                    throw std::invalid_argument("destination");
                if (type->GetSelection() == 1) {
                    long bits = 0;
                    if (!prefix->GetValue().IsNumber() || !prefix->GetValue().ToLong(&bits) || bits < 1 ||
                        bits > (ipv6 ? 128 : 32)) {
                        warn(tr("Use 1–32 for IPv4 or 1–128 for IPv6.",
                                "Укажите 1–32 для IPv4 или 1–128 для IPv6."));
                        return;
                    }
                    value += wxString::Format("/%ld", bits);
                }
                auto rule = exclusions("*@" + S(value)).at(0);
                if (type->GetSelection() == 2 ? rule.host.empty() : !rule.family || !rule.bits)
                    throw std::invalid_argument("type");
                if (destinations->GetLastPosition() + static_cast<long>(value.length()) + 1 > 8192) {
                    warn(tr("The list is too long.", "Список слишком длинный."));
                    return;
                }
                wxStringTokenizer lines(destinations->GetValue(), "\r\n");
                while (lines.HasMoreTokens()) {
                    auto line = lines.GetNextToken().Trim().Trim(false);
                    if (line.empty())
                        continue;
                    if (line.Contains("@"))
                        throw std::invalid_argument("destination");
                    if (sameExclusion(rule, exclusions("*@" + S(line)).at(0))) {
                        warn(tr("Duplicate destination.", "Такой адрес уже есть."));
                        return;
                    }
                }
            } catch (const std::invalid_argument&) {
                warn(tr("Check the destination and its type.", "Проверьте адрес назначения и его тип."));
                return;
            }
            auto draft = destinations->GetValue();
            if (!draft.empty() && !draft.EndsWith("\n"))
                draft += "\n";
            destinations->SetValue(draft + value);
            dlg.EndModal(wxID_OK);
        },
        wxID_OK);
    dlg.ShowModal();
}

inline void addExclusion(wxWindow* parent, wxTextCtrl* rules, bool ru) {
    auto tr = [ru](const char* en, const char* rs) { return W(ru ? rs : en); };
    wxDialog dlg(parent, wxID_ANY, tr("Add exclusion", "Добавить исключение"));
    auto box = new wxBoxSizer(wxVERTICAL);
    auto body = new wxBoxSizer(wxVERTICAL);
    box->Add(body, 1, wxEXPAND | wxALL, dlg.FromDIP(14));
    auto warn = [&](const wxString& message) {
        wxMessageBox(message, dlg.GetTitle(), wxOK | wxICON_WARNING, &dlg);
    };
    label(&dlg, row(body), tr("Executable name (e.g. sync.exe)", "Имя программы (например, sync.exe)"), true);
    auto app = new wxTextCtrl(&dlg, wxID_ANY, {}, wxDefaultPosition, dlg.FromDIP(wxSize(420, -1)));
    body->Add(app, 0, wxEXPAND);
    auto source = row(body);
    auto browse = button(&dlg, source, tr("Choose file…", "Выбрать файл…"), [&] {
        wxFileDialog file(&dlg, tr("Choose an application", "Выберите программу"), "", "", "*.exe",
                          wxFD_OPEN | wxFD_FILE_MUST_EXIST);
        if (file.ShowModal() == wxID_OK)
            app->SetValue(file.GetFilename());
    });
    auto running = button(&dlg, source, tr("Running processes…", "Запущенные процессы…"), [&] {
        auto names = runningExecutables();
        if (names.empty()) {
            warn(tr("No processes found.", "Не удалось получить список процессов."));
            return;
        }
        wxSingleChoiceDialog choose(&dlg, tr("Choose an application", "Выберите программу"),
                                    tr("Running processes", "Запущенные процессы"), names);
        if (choose.ShowModal() == wxID_OK)
            app->SetValue(choose.GetStringSelection());
    });
    auto any = check(&dlg, row(body), tr("Any application", "Все программы"), false);
    auto limited =
        check(&dlg, row(body), tr("Only specified destinations", "Только указанные адреса назначения"), false);
    auto hint = new wxStaticText(&dlg, wxID_ANY,
                                 tr("One IP address, CIDR network or DNS name per line",
                                    "По одному IP-адресу, сети CIDR или DNS-имени на строку"));
    body->Add(hint, 0, wxTOP | wxBOTTOM, 5);
    auto ips = new wxTextCtrl(&dlg, wxID_ANY, {}, wxDefaultPosition, dlg.FromDIP(wxSize(420, 92)), wxTE_MULTILINE);
    body->Add(ips, 1, wxEXPAND);
    auto add = button(&dlg, row(body), tr("Add destination…", "Добавить адрес назначения…"),
                      [&] { addDestination(&dlg, ips, ru); });
    auto update = [&] {
        app->Enable(!any->IsChecked());
        browse->Enable(!any->IsChecked());
        running->Enable(!any->IsChecked());
        if (any->IsChecked())
            limited->SetValue(true);
        limited->Enable(!any->IsChecked());
        add->Enable(limited->IsChecked());
        ips->Enable(limited->IsChecked());
        hint->Enable(limited->IsChecked());
    };
    dlg.Bind(wxEVT_CHECKBOX, [&](wxCommandEvent&) { update(); });
    update();
    body->Add(dlg.CreateButtonSizer(wxOK | wxCANCEL), 0, wxEXPAND | wxTOP, 12);
    dlg.FindWindow(wxID_OK)->SetLabel(tr("Add", "Добавить"));
    dlg.FindWindow(wxID_CANCEL)->SetLabel(tr("Cancel", "Отмена"));
    dlg.SetSizerAndFit(box);
    dlg.CentreOnParent();
    dlg.Bind(
        wxEVT_BUTTON,
        [&](wxCommandEvent&) {
            constexpr size_t limit = 8192;
            const auto tooLong = tr("The list exceeds 8192 characters.", "Список превышает 8192 символа.");
            if ((!any->IsChecked() && app->GetLastPosition() > 1100) ||
                (limited->IsChecked() && ips->GetLastPosition() > long(limit))) {
                warn(tr("The name or address list is too long.", "Слишком длинное имя или список адресов."));
                return;
            }
            wxString name = any->IsChecked() ? wxString("*") : app->GetValue().Trim().Trim(false);
            if (!any->IsChecked() && (name.Contains("*") || name.Contains("@") || name.Contains("\r") ||
                                      name.Contains("\n") || !name.Lower().EndsWith(".exe"))) {
                warn(tr("Enter an EXE name without a path or @.", "Введите имя EXE без пути и символа @."));
                return;
            }
            wxString draft = rules->GetValue();
            if (!draft.empty() && !draft.EndsWith("\n"))
                draft += "\n";
            if (limited->IsChecked() || any->IsChecked()) {
                wxStringTokenizer lines(ips->GetValue(), "\r\n");
                size_t added = 0;
                while (lines.HasMoreTokens()) {
                    auto ip = lines.GetNextToken().Trim().Trim(false);
                    if (ip.empty())
                        continue;
                    if (ip.Contains("@")) {
                        warn(tr("Enter only IP addresses, networks or DNS names.",
                                "Введите только IP-адреса, сети или DNS-имена."));
                        return;
                    }
                    if (added == 128) {
                        warn(tr("At most 128 rules are allowed.", "Допускается не более 128 правил."));
                        return;
                    }
                    if (draft.length() + (added ? 1 : 0) + name.length() + 1 + ip.length() > limit) {
                        warn(tooLong);
                        return;
                    }
                    if (added++)
                        draft += "\n";
                    draft += name + "@" + ip;
                }
                if (!added) {
                    warn(tr("Enter at least one destination.", "Укажите хотя бы один адрес назначения."));
                    return;
                }
            } else {
                if (draft.length() + name.length() > limit) {
                    warn(tooLong);
                    return;
                }
                draft += name;
            }
            try {
                auto parsed = exclusions(S(draft));
                auto first = exclusions(S(rules->GetValue())).size();
                for (size_t i = first; i < parsed.size(); ++i) {
                    for (size_t j = 0; j < i; ++j) {
                        if (sameExclusion(parsed[i], parsed[j])) {
                            warn(tr("Duplicate exclusion.", "Такое исключение уже есть."));
                            return;
                        }
                    }
                }
            } catch (const std::invalid_argument& e) {
                warn(tr("Invalid rule or more than 128 rules, line ",
                        "Ошибка или превышен лимит 128 правил, строка ") +
                     W(e.what()));
                return;
            }
            rules->SetValue(draft);
            dlg.EndModal(wxID_OK);
        },
        wxID_OK);
    dlg.ShowModal();
}
} // namespace quota
