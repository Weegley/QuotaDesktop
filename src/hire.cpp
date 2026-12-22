#include "core.h"
#include <wx/wx.h>
#include <wx/datectrl.h>
#include <wx/dateevt.h>
#include <algorithm>

namespace quota {

// The entire Sign-On preview is local. It deliberately has no Client or
// Transport and never changes the active account or Internet connection.
void previewHire(wxWindow* parent, bool russian) {
    auto tr = [russian](const char* en, const char* ru) { return wxString::FromUTF8(russian ? ru : en); };
    wxDialog dlg(parent, wxID_ANY, tr("Sign-On · Offline preview", "Sign-On · Локальная проверка"));
    const int gap = dlg.FromDIP(10), width = dlg.FromDIP(440);
    auto* layout = new wxBoxSizer(wxVERTICAL);
    auto label = [&](const wxString& title) {
        auto* text = new wxStaticText(&dlg, wxID_ANY, title);
        text->Wrap(width);
        layout->Add(text, 0, wxEXPAND | wxLEFT | wxRIGHT | wxTOP, gap);
        return text;
    };
    auto* notice = label(tr("Simulation only. No application will be sent to the vessel.",
                            "Только демонстрация. Заявка на судно не отправляется."));
    notice->SetFont(notice->GetFont().Bold());

    // Use calendar components in UTC, with the original time of day retained
    // for the selected end date. DatePicker itself has no time zone.
    const auto now = wxDateTime::Now();
    const auto day = now.GetDay(wxDateTime::UTC);
    const auto month = now.GetMonth(wxDateTime::UTC);
    const int year = now.GetYear(wxDateTime::UTC);
    const auto next = month == wxDateTime::Dec ? wxDateTime::Jan : wxDateTime::Month(month + 1);
    const int nextYear = year + (month == wxDateTime::Dec);
    const wxDateTime today(day, month, year);
    const wxDateTime suggestion((std::min)(day, wxDateTime::GetNumberOfDays(next, nextYear)), next, nextYear);
    const wxString from = now.Format("%Y-%m-%dT%H:%M:%SZ", wxDateTime::UTC);
    const wxString time = from.Mid(10);
    label(tr("From · UTC   ", "Начало · UTC   ") + from);
    label(tr("Contract end · UTC", "Окончание контракта · UTC"));
    auto* date = new wxDatePickerCtrl(&dlg, wxID_ANY, suggestion, wxDefaultPosition, wxDefaultSize,
                                      wxDP_DROPDOWN | wxDP_SHOWCENTURY);
    date->SetRange(today, wxDefaultDateTime);
    layout->Add(date, 0, wxEXPAND | wxLEFT | wxRIGHT | wxTOP, gap);
    auto* confirm = new wxCheckBox(&dlg, wxID_ANY, tr("Use this end date", "Подтверждаю дату окончания"));
    layout->Add(confirm, 0, wxLEFT | wxRIGHT | wxTOP, gap);
    label(tr("Simulated outcome", "Сценарий проверки"));
    auto* choice = new wxChoice(&dlg, wxID_ANY);
    choice->Append(tr("Approve after 3 seconds", "Одобрить через 3 секунды"));
    choice->Append(tr("Keep pending", "Оставить на рассмотрении"));
    choice->Append(tr("Reject after 3 seconds", "Отклонить через 3 секунды"));
    choice->Append(tr("Expired contract", "Контракт истёк"));
    choice->Append(tr("Sign in again", "Повторный вход"));
    choice->Append(tr("Server unavailable", "Сервер недоступен"));
    choice->Append(tr("Stationary account", "Стационарная учётная запись"));
    choice->SetSelection(0);
    layout->Add(choice, 0, wxEXPAND | wxLEFT | wxRIGHT | wxTOP, gap);
    auto* status =
        label(tr("Select and confirm the contract end date.", "Выберите и подтвердите дату окончания контракта."));
    status->SetMinSize(wxSize(width, 5 * status->GetCharHeight()));
    auto* buttons = new wxBoxSizer(wxHORIZONTAL);
    auto* run = new wxButton(&dlg, wxID_ANY, tr("Simulate", "Проверить"));
    auto* reset = new wxButton(&dlg, wxID_ANY, tr("Reset", "Сбросить"));
    auto* close = new wxButton(&dlg, wxID_CANCEL, tr("Close", "Закрыть"));
    buttons->Add(run, 0, wxRIGHT, gap);
    buttons->Add(reset);
    buttons->AddStretchSpacer();
    buttons->Add(close);
    layout->Add(buttons, 0, wxEXPAND | wxALL, gap);
    dlg.SetSizerAndFit(layout);
    dlg.CentreOnParent();
    wxTimer timer(&dlg);
    bool pending = false;
    auto update = [&](HireState state) {
        pending = state == HireState::Pending;
        wxString message;
        switch (state) {
        case HireState::Form:
            message = tr("Select and confirm the contract end date.",
                         "Выберите и подтвердите дату окончания контракта.");
            break;
        case HireState::Pending:
            message =
                tr("Pending approval. Checking every 3 seconds.", "Ожидание решения. Проверка каждые 3 секунды.");
            break;
        case HireState::Accepted:
            message = tr("Approved. Internet access would be available.",
                         "Одобрено. Можно перейти на вкладку «Интернет».");
            break;
        case HireState::Rejected:
            message = tr("Application declined.", "Заявка отклонена.");
            break;
        case HireState::Expired:
            message =
                tr("Contract expired. A new Sign-On is required.", "Контракт истёк. Требуется новая регистрация.");
            break;
        case HireState::Login:
            message = tr("Sign in again to check the application.", "Войдите снова, чтобы проверить заявку.");
            break;
        default:
            message = tr("Unable to check the application. Decision unknown.",
                         "Не удалось проверить заявку. Решение неизвестно.");
            break;
        }
        if (choice->GetSelection() == 6 && state == HireState::Accepted)
            message = tr("Stationary account. No application required.",
                         "Стационарная учётная запись. Регистрация не требуется.");
        else if (confirm->IsChecked() && state != HireState::Expired) {
            message += "\n" + tr("Until ", "До ") + date->GetValue().FormatISODate() + time;
            if (date->GetValue() <= today + wxDateSpan::Days(7))
                message += "\n" + tr("Warning: contract ends within a week.",
                                     "Внимание! Контракт заканчивается в течение недели.");
        }
        status->SetLabel(message);
        status->Wrap(width);
        date->Enable(!pending && choice->GetSelection() != 6);
        confirm->Enable(date->IsEnabled());
        run->Enable(!pending && (confirm->IsChecked() || choice->GetSelection() == 6));
        if (!pending)
            timer.Stop();
        dlg.Layout();
    };
    date->Bind(wxEVT_DATE_CHANGED, [&](wxDateEvent&) {
        confirm->SetValue(true);
        update(HireState::Form);
    });
    confirm->Bind(wxEVT_CHECKBOX, [&](wxCommandEvent&) { update(HireState::Form); });
    choice->Bind(wxEVT_CHOICE, [&](wxCommandEvent&) { update(pending ? HireState::Pending : HireState::Form); });
    reset->Bind(wxEVT_BUTTON, [&](wxCommandEvent&) {
        date->SetValue(suggestion);
        confirm->SetValue(false);
        update(readHire({204, {}}));
    });
    run->Bind(wxEVT_BUTTON, [&](wxCommandEvent&) {
        if (choice->GetSelection() == 6) {
            update(HireState::Accepted);
            return;
        }
        const wxString to = date->GetValue().FormatISODate() + time;
        if (!confirm->IsChecked() || hireRequest(from.ToStdString(), to.ToStdString()).empty()) {
            update(HireState::Form);
            return;
        }
        update(readHire({200, R"({"status":0})"}));
        timer.Start(3000);
    });
    dlg.Bind(
        wxEVT_TIMER,
        [&](wxTimerEvent&) {
            if (!pending)
                return;
            Response result;
            switch (choice->GetSelection()) {
            case 0:
            case 6:
                result = {200, R"({"status":1})"};
                break;
            case 1:
                result = {200, R"({"status":0})"};
                break;
            case 2:
                result = {204, {}};
                break;
            case 3:
                result = {400, R"({"detail":"User must have a hire"})"};
                break;
            case 4:
                result = {401, {}};
                break;
            default:
                result = {0, {}};
                break;
            }
            update(readHire(result, true));
        },
        timer.GetId());
    update(readHire({204, {}}));
    dlg.ShowModal();
    timer.Stop();
}
} // namespace quota
