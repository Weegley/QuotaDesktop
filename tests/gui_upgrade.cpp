// Local, opt-in end-to-end test. Never linked into the portable application.
#include "exclusion_dialog.h"
#include <wx/modalhook.h>
#include <source_location>

namespace quota {
namespace {
void trace(const std::string& event) {
    std::ofstream("gui.log", std::ios::app) << QUOTA_VERSION << " " << event << '\n';
}
void require(bool ok, std::source_location site = std::source_location::current()) {
    if (!ok) {
        trace("Assertion failed on line " + std::to_string(site.line()));
        ExitProcess(9);
    }
}
void click(wxWindow* button) {
    require(button && button->IsEnabled());
    wxCommandEvent event(wxEVT_BUTTON, button->GetId());
    event.SetEventObject(button);
    trace("Click " + S(button->GetLabel()));
    button->GetEventHandler()->ProcessEvent(event);
    trace("Click returned");
}
wxWindow* findButton(wxWindow* parent, const wxString& name) {
    for (auto child : parent->GetChildren())
        if (wxDynamicCast(child, wxButton) && child->GetLabel() == name)
            return child;
    return nullptr;
}
} // namespace

class UpgradeTestApp final : public wxApp, public wxModalDialogHook {
    Frame* frame{};
    bool restarted{}, compact{}, registered{};
    int confirmations = 0;
    std::optional<int> code;

    void testTraffic() {
        namespace fs = std::filesystem;
        auto before = fs::current_path();
        auto root = fs::temp_directory_path() / ("qd-monitor-" + std::to_string(GetCurrentProcessId()) + "-" +
                                                 std::to_string(GetTickCount64()));
        require(fs::create_directory(root));
        fs::current_path(root);
        Preferences p;
        p.language = 1;
        p.autoProfile = p.notify = false;
        p.current().username = "master@example.invalid";
        p.current().trusted = "ship";
        frame = new Frame(std::move(p), false, true);
        require(!frame->IsShown() && !frame->trafficWriter && !frame->job.valid());
        {
            // History is display-only. A delayed response may not occupy the
            // session worker, authorize a connection, or cross a profile reset.
            auto original = frame->state;
            auto session = frame->session;
            frame->session = std::make_shared<Session>(frame->profile());
            frame->state.authenticated = frame->state.trusted = true;
            frame->state.carrierId = 25;
            frame->state.quotaKnown = false;
            UsageReport first;
            first.loaded = true;
            Carrier row;
            row.id = 25;
            row.name = "Link";
            row.days.push_back({"2026-12-21", 12.5});
            first.carriers.push_back(row);
            frame->historyReport.merge(first);
            frame->renderUsage();
            require(frame->days->GetItemCount() == 1);
            const auto updated = frame->dailyUpdated->GetLabel();
            require(updated.Contains("Updated ") && updated.Contains(frame->usageRows().front().dailyAsOf));
            const auto previousTab = frame->book->GetSelection();
            frame->book->ChangeSelection(2);
            const auto now = Clock::now();
            frame->nextUsage = now + std::chrono::seconds(60);
            require(!frame->usageDue(now + std::chrono::seconds(59)));
            require(frame->usageDue(frame->nextUsage));
            frame->book->ChangeSelection(1);
            require(!frame->usageDue(frame->nextUsage));
            frame->book->ChangeSelection(2);
            std::promise<UsageReport> slow;
            frame->historyStop = std::make_shared<std::atomic_bool>(false);
            frame->historyJob = slow.get_future();
            require(!frame->usageDue(frame->nextUsage));
            frame->refreshView();
            require(!frame->busy() && !frame->readStats->IsEnabled());
            UsageReport failed;
            failed.timedOut = true;
            slow.set_value(failed);
            frame->pollHistory();
            require(!frame->state.quotaKnown && frame->days->GetItemCount() == 1 &&
                    frame->dailyNote->GetLabel().Contains("Stale"));
            require(frame->dailyUpdated->GetLabel() == updated && !frame->usageDue(Clock::now()));
            frame->book->ChangeSelection(previousTab);
            std::promise<UsageReport> late;
            auto stop = frame->historyStop = std::make_shared<std::atomic_bool>(false);
            frame->historyJob = late.get_future();
            frame->cancelHistory(true);
            late.set_value(first);
            frame->pollHistory();
            require(stop->load() && !frame->historyJob.valid() && frame->usageRows().empty());
            frame->renderUsage();
            require(frame->dailyUpdated->GetLabel().empty());
            frame->state = original;
            frame->session = session;
            frame->renderUsage();
            frame->refreshView();
        }
        {
            IP_ADAPTER_UNICAST_ADDRESS entry{};
            entry.DadState = IpDadStatePreferred;
            entry.ValidLifetime = entry.PreferredLifetime = 600;
            sockaddr_in v4{};
            v4.sin_family = AF_INET;
            entry.Address = {reinterpret_cast<sockaddr*>(&v4), sizeof(v4)};
            entry.OnLinkPrefixLength = 21;
            require(InetPtonA(AF_INET, "10.12.31.50", &v4.sin_addr) == 1);
            require(assignedNetwork(entry) == "10.12.24.0/21");
            entry.OnLinkPrefixLength = 0;
            require(assignedNetwork(entry).empty());
            entry.OnLinkPrefixLength = 16;
            require(InetPtonA(AF_INET, "169.254.3.5", &v4.sin_addr) == 1 && assignedNetwork(entry).empty());
            sockaddr_in6 v6{};
            v6.sin6_family = AF_INET6;
            entry.Address = {reinterpret_cast<sockaddr*>(&v6), sizeof(v6)};
            entry.OnLinkPrefixLength = 57;
            require(InetPtonA(AF_INET6, "fd01:2:3:abff::1", &v6.sin6_addr) == 1);
            require(assignedNetwork(entry) == "fd01:2:3:ab80::/57");
            entry.DadState = IpDadStateTentative;
            require(assignedNetwork(entry).empty());
            require(currentNetworks("").empty());
            wxTextCtrl draft(frame, wxID_ANY, "old.exe", wxDefaultPosition, wxDefaultSize, wxTE_MULTILINE);
            struct AddRule final : wxModalDialogHook {
                int warnings = 0, destinations = 0;
                int Enter(wxDialog* dialog) override {
                    if (auto prompt = dynamic_cast<wxMessageDialog*>(dialog)) {
                        ++warnings;
                        return wxID_OK;
                    }
                    if (dialog->GetTitle() == "Add destination") {
                        dialog->CallAfter([dialog, this] {
                            wxChoice* type = nullptr;
                            wxCheckListBox* subnets = nullptr;
                            wxTextCtrl *address = nullptr, *prefix = nullptr;
                            for (auto child : dialog->GetChildren()) {
                                if (auto choice = wxDynamicCast(child, wxChoice))
                                    type = choice;
                                if (auto list = wxDynamicCast(child, wxCheckListBox))
                                    subnets = list;
                                if (auto input = wxDynamicCast(child, wxTextCtrl)) {
                                    if (address)
                                        prefix = input;
                                    else
                                        address = input;
                                }
                            }
                            require(type && subnets && address && prefix);
                            auto select = [&](int index) {
                                type->SetSelection(index);
                                wxCommandEvent event(wxEVT_CHOICE, type->GetId());
                                event.SetEventObject(type);
                                type->GetEventHandler()->ProcessEvent(event);
                            };
                            if (++destinations == 1) {
                                select(3);
                                require(type->GetStringSelection() == "Current network");
                                require(subnets->IsShown() && !subnets->GetCount() && !address->IsShown());
                                require(!dialog->FindWindow(wxID_OK)->IsEnabled());
                                wxArrayString dual;
                                dual.Add("10.12.24.0/21");
                                dual.Add("fd01:2:3:ab80::/57");
                                previewSubnets(subnets, dual);
                                auto checked = selectedSubnets(subnets);
                                require(checked.size() == 2 && checked[0] == dual[0] && checked[1] == dual[1]);
                                subnets->Check(0, false);
                                checked = selectedSubnets(subnets);
                                require(checked.size() == 1 && checked[0] == dual[1]);
                                select(0);
                                require(dialog->FindWindow(wxID_OK)->IsEnabled() && address->IsShown());
                                address->SetValue("192.0.2.8");
                                dialog->EndModal(wxID_CANCEL);
                                return;
                            }
                            if (destinations == 2) {
                                select(1);
                                address->SetValue("192.0.2.0");
                                require(prefix->GetValue() == "24");
                                address->SetValue("2001:db8::");
                                require(prefix->GetValue() == "64");
                                prefix->SetValue("32");
                            } else {
                                select(2);
                                address->SetValue("dualog.pc");
                            }
                            click(dialog->FindWindow(wxID_OK));
                            require(warnings == 2);
                        });
                        return wxID_NONE;
                    }
                    require(dialog->GetTitle() == "Add exclusion");
                    dialog->CallAfter([dialog, this] {
                        wxTextCtrl *app = nullptr, *ips = nullptr;
                        for (auto child : dialog->GetChildren()) {
                            if (auto input = wxDynamicCast(child, wxTextCtrl)) {
                                if (input->IsMultiLine())
                                    ips = input;
                                else
                                    app = input;
                            }
                            if (auto box = wxDynamicCast(child, wxCheckBox);
                                box && box->GetLabel() == "Only specified destinations") {
                                box->SetValue(true);
                                wxCommandEvent event(wxEVT_CHECKBOX, box->GetId());
                                event.SetEventObject(box);
                                box->GetEventHandler()->ProcessEvent(event);
                            }
                        }
                        require(app && ips && ips->IsEnabled());
                        app->SetValue("sync.exe");
                        ips->SetValue("192.0.2.1@10.0.0.1");
                        click(dialog->FindWindow(wxID_OK));
                        require(warnings == 1);
                        app->SetValue(wxString('a', 200) + ".exe");
                        wxString addresses;
                        for (int i = 1; i <= 50; ++i)
                            addresses += wxString::Format("192.0.2.%d\n", i);
                        ips->SetValue(addresses);
                        click(dialog->FindWindow(wxID_OK));
                        require(warnings == 2);
                        app->SetValue("sync.exe");
                        ips->SetValue("192.0.2.1");
                        auto add = findButton(dialog, W("Add destination…"));
                        click(add);
                        require(ips->GetValue() == "192.0.2.1");
                        click(add);
                        click(add);
                        require(ips->GetValue() == "192.0.2.1\n2001:db8::/32\ndualog.pc");
                        click(dialog->FindWindow(wxID_OK));
                        require(warnings == 2);
                    });
                    return wxID_NONE;
                }
            } wizard;
            wizard.Register();
            addExclusion(frame, &draft, false);
            require(draft.GetValue() == "old.exe\nsync.exe@192.0.2.1\nsync.exe@2001:db8::/32\nsync.exe@dualog.pc");
            require(wizard.warnings == 2 && frame->prefs.appRules.empty());
            wizard.Unregister();
            struct ScopedRule final : wxModalDialogHook {
                int Enter(wxDialog* dialog) override {
                    if (auto choose = dynamic_cast<wxMultiChoiceDialog*>(dialog)) {
                        choose->CallAfter([choose] {
                            wxArrayInt selected;
                            selected.Add(0);
                            selected.Add(1);
                            choose->SetSelections(selected);
                            click(choose->FindWindow(wxID_OK));
                        });
                        return wxID_NONE;
                    }
                    require(dialog->GetTitle() == "Add exclusion");
                    dialog->CallAfter([dialog] {
                        wxChoice* network = nullptr;
                        for (auto child : dialog->GetChildren()) {
                            if (auto choice = wxDynamicCast(child, wxChoice))
                                network = choice;
                            if (auto input = wxDynamicCast(child, wxTextCtrl))
                                input->SetValue(input->IsMultiLine() ? "192.0.2.1\n2001:db8::/32" : "sync.exe");
                            if (auto box = wxDynamicCast(child, wxCheckBox);
                                box && box->GetLabel() == "Only specified destinations")
                                box->SetValue(true);
                        }
                        require(network && network->GetStringSelection() == "All networks");
                        require(network->SetStringSelection("Ship"));
                        click(findButton(dialog, W("Accounts…")));
                        click(dialog->FindWindow(wxID_OK));
                    });
                    return wxID_NONE;
                }
            } scoped;
            const std::string a(64, 'a'), b(64, 'b'), guid = "{12345678-1234-1234-ABCD-123456789ABC}";
            scoped.Register();
            draft.SetValue("sync.exe@192.0.2.1");
            addExclusion(frame, &draft, false, {}, {{a, "First"}, {b, "Second"}, {std::string(64, 'c'), "Third"}},
                         {{guid, "Ship"}});
            scoped.Unregister();
            const auto suffix = "|accounts=" + a + "," + b + "|network=" + guid;
            require(S(draft.GetValue()) == "sync.exe@192.0.2.1\nsync.exe@192.0.2.1" + suffix +
                                             "\nsync.exe@2001:db8::/32" + suffix);
            require(frame->prefs.appRules.empty());
        }
        struct ChartTest final : wxModalDialogHook {
            wxRect expected;
            bool reopened = false;
            int Enter(wxDialog* dialog) override {
                if (dialog->GetTitle() == "Add exclusion") {
                    wxChoice* networks = nullptr;
                    for (auto child : dialog->GetChildren())
                        if (auto choice = wxDynamicCast(child, wxChoice))
                            networks = choice;
                    require(networks && networks->GetCount() == 2 && networks->GetString(1) == "Ship");
                    return wxID_CANCEL;
                }
                if (auto message = dynamic_cast<wxMessageDialog*>(dialog)) {
                    require(message->GetMessage().Contains("Discard"));
                    return wxID_NO;
                }
                require(dialog->GetTitle() == "Monitoring");
                dialog->CallAfter([this, dialog] {
                    if (reopened) {
                        auto tabs = wxDynamicCast(dialog->GetChildren().GetFirst()->GetData(), wxNotebook);
                        require(tabs);
                        wxListCtrl* report = nullptr;
                        for (auto child : tabs->GetPage(0)->GetChildren())
                            if (auto table = wxDynamicCast(child, wxListCtrl))
                                report = table;
                        require(report && report->GetItemCount() == 5);
                        for (int row : {0, 1}) {
                            wxRect rect;
                            require(report->GetItemRect(row, rect));
                            wxMouseEvent hover(wxEVT_MOTION);
                            hover.SetPosition(rect.GetPosition() + wxPoint(12, rect.height / 2));
                            report->GetEventHandler()->ProcessEvent(hover);
                            require(report->GetToolTipText().StartsWith(report->GetItemText(row) + "\n"));
                        }
                        wxMouseEvent leave(wxEVT_LEAVE_WINDOW);
                        report->GetEventHandler()->ProcessEvent(leave);
                        require(report->GetToolTipText().empty());
                        dialog->EndModal(wxID_CLOSE);
                        return;
                    }
                    if (!expected.IsEmpty()) {
                        require(dialog->GetRect() == expected);
                        reopened = true;
                        dialog->EndModal(wxID_CLOSE);
                        return;
                    }
                    auto tabs = wxDynamicCast(dialog->GetChildren().GetFirst()->GetData(), wxNotebook);
                    require(tabs);
                    wxChoice* mode = nullptr;
                    wxWindow* graph = nullptr;
                    for (auto child : tabs->GetPage(0)->GetChildren()) {
                        if (auto choice = wxDynamicCast(child, wxChoice);
                            choice && choice->FindString("Hourly") != wxNOT_FOUND)
                            mode = choice;
                        if (wxDynamicCast(child, wxPanel) && child->HasFlag(wxFULL_REPAINT_ON_RESIZE))
                            graph = child;
                    }
                    require(mode && graph);
                    auto width = graph->GetClientSize().x;
                    for (int delta : {215, -215}) {
                        dialog->SetSize(dialog->GetSize() + wxSize(delta, 0));
                        dialog->Layout();
                        graph->Update();
                        require(graph->GetClientSize().x == width + (delta > 0 ? delta : 0));
                    }
                    auto apply = dialog->FindWindow(wxID_APPLY);
                    auto close = dialog->FindWindow(wxID_CLOSE);
                    require(apply && close && apply->GetParent() == dialog && !apply->IsEnabled());
                    tabs->SetSelection(1);
                    wxTextCtrl* draft = nullptr;
                    for (auto child : tabs->GetPage(1)->GetChildren())
                        if (auto input = wxDynamicCast(child, wxTextCtrl))
                            draft = input;
                    require(draft && draft->IsEmpty());
                    wxCheckBox* local = nullptr;
                    for (auto child : tabs->GetPage(1)->GetChildren())
                        if (auto field = wxDynamicCast(child, wxCheckBox);
                            field && field->GetLabel() == "Exclude local traffic")
                            local = field;
                    require(local && local->IsChecked());
                    local->SetValue(false);
                    wxCommandEvent changed(wxEVT_CHECKBOX, local->GetId());
                    changed.SetEventObject(local);
                    local->GetEventHandler()->ProcessEvent(changed);
                    require(apply->IsEnabled());
                    click(apply);
                    require(!loadSettings(configPath()).excludeLocalServiceTraffic && !apply->IsEnabled());
                    click(findButton(tabs->GetPage(1), W("Add exclusion…")));
                    wxListCtrl* restricted = nullptr;
                    for (auto child : tabs->GetPage(1)->GetChildren())
                        if (auto list = wxDynamicCast(child, wxListCtrl))
                            restricted = list;
                    require(restricted && restricted->GetColumnCount() == 3 && restricted->GetItemCount() == 1);
                    require(restricted->GetItemText(0, 0) == "local.exe" &&
                            restricted->GetItemText(0, 1) == "aaaaaaaa" &&
                            restricted->GetItemText(0, 2) == "All networks");
                    const int oldWidth = restricted->GetColumnWidth(1);
                    dialog->SetSize(dialog->GetSize() + wxSize(150, 0));
                    dialog->Layout();
                    require(restricted->GetColumnWidth(1) > oldWidth);
                    draft->SetValue("sync.exe@dualog.pc");
                    require(apply->IsEnabled() && tabs->GetPageText(1).EndsWith("*"));
                    tabs->SetSelection(2);
                    require(!apply->IsEnabled());
                    click(close);
                    require(dialog->IsModal() && draft->GetValue() == "sync.exe@dualog.pc");
                    tabs->SetSelection(1);
                    click(apply);
                    require(!apply->IsEnabled() && !tabs->GetPageText(1).EndsWith("*"));
                    require(loadSettings(configPath()).appRules == "sync.exe@dualog.pc\nlocal.exe|accounts=" + std::string(64, 'a'));
                    restricted->SetItemState(0, wxLIST_STATE_SELECTED, wxLIST_STATE_SELECTED);
                    require(findButton(tabs->GetPage(1), "Remove")->IsEnabled());
                    click(findButton(tabs->GetPage(1), "Remove"));
                    require(restricted->GetItemCount() == 0 && apply->IsEnabled());
                    click(apply);
                    require(loadSettings(configPath()).appRules == "sync.exe@dualog.pc");
                    draft->Clear();
                    click(apply);
                    tabs->SetSelection(0);
                    // Change range rapidly, then close with a pending read.
                    for (int index : {1, 0, 1}) {
                        mode->SetSelection(index);
                        wxCommandEvent event(wxEVT_CHOICE, mode->GetId());
                        event.SetEventObject(mode);
                        mode->GetEventHandler()->ProcessEvent(event);
                    }
                    const auto area = wxDisplay(dialog).GetClientArea();
                    auto size = dialog->GetMinSize() + dialog->FromDIP(wxSize(42, 26));
                    size.DecTo(area.GetSize());
                    dialog->SetSize(wxRect(area.GetPosition() + wxPoint(12, 9), size));
                    expected = dialog->GetRect();
                    click(close);
                });
                return wxID_NONE;
            }
        } chart;
        frame->prefs.appRules = "local.exe|accounts=" + std::string(64, 'a');
        const auto originalProfile = frame->profile();
        frame->profile().network = "adapter|server|{11111111-1111-1111-1111-111111111111}|Ship";
        frame->profile().ssid = "Ship";
        frame->profile().meterOriginal = {"adapter", "{22222222-2222-2222-2222-222222222222}", "Ship", 1, 2};
        // Feed completed read-only probes without changing the host network.
        frame->profile().autoMeter = true;
        frame->meterRequest = frame->profile().meterOriginal;
        const auto meterProbe = [&](DWORD error, MeteredState value) {
            frame->nextMeterNetwork = frame->nextMeter = Clock::now() + std::chrono::seconds(30);
            std::promise<std::pair<DWORD, MeteredState>> result;
            frame->meterRead = result.get_future();
            result.set_value({error, value});
            frame->meterCheck();
            require(!frame->meterRead.valid());
        };
        const auto warnings = [&] {
            return std::count_if(frame->history.begin(), frame->history.end(),
                                 [](const auto& row) { return row.level == 2; });
        };
        const auto records = warnings();
        meterProbe(ERROR_NOT_CONNECTED, {});
        meterProbe(ERROR_NOT_CONNECTED, {});
        require(frame->meterWaiting && warnings() == records);
        auto otherNetwork = frame->meterRequest;
        otherNetwork.network = "different";
        meterProbe(0, otherNetwork);
        require(frame->meterWaiting && warnings() == records &&
                frame->nextMeter <= Clock::now() + std::chrono::seconds(3));
        const auto deadline = frame->meterMismatchUntil;
        meterProbe(0, otherNetwork);
        require(frame->meterWaiting && frame->nextMeter == deadline && warnings() == records);
        frame->meterMismatchUntil = Clock::now() - std::chrono::seconds(1);
        meterProbe(0, otherNetwork);
        require(!frame->meterWaiting && warnings() == records + 1);
        meterProbe(ERROR_INVALID_PARAMETER, {});
        require(!frame->meterWaiting && warnings() == records + 2);
        auto connected = frame->meterRequest;
        connected.cost = 2;
        meterProbe(0, connected);
        require(!frame->meterWaiting && !frame->meterError && frame->meterStatus == "Metered");
        frame->profile().autoMeter = false;
        chart.Register();
        frame->monitorDialog();
        frame->prefs.dialogs = loadSettings(configPath()).dialogs;
        require(frame->prefs.dialogs.contains("monitor"));
        frame->monitorDialog();
        require(chart.reopened);
        // Use deterministic demo rows for hover and leave, independent of the async history reader.
        frame->demo = true;
        frame->monitorDialog();
        frame->demo = false;
        chart.Unregister();
        // A disconnected monitor and a scale change must not leave the dialog off-screen.
        frame->prefs.dialogs["probe"] = {-90000, -90000, 1600, 1000, 192};
        {
            wxDialog probe(frame, wxID_ANY, "Probe", wxDefaultPosition, wxDefaultSize,
                           wxDEFAULT_DIALOG_STYLE | wxRESIZE_BORDER);
            probe.CallAfter([&] {
                const auto area = wxDisplay(&probe).GetClientArea();
                auto size = probe.FromDIP(wxSize(800, 500));
                size.DecTo(area.GetSize());
                require(area.Contains(probe.GetRect()) && probe.GetSize() == size);
                probe.EndModal(wxID_CANCEL);
            });
            require(showResizable(probe, "probe") == wxID_CANCEL);
            require(loadSettings(configPath()).dialogs.at("probe").x != -90000);
        }
        frame->profile() = originalProfile;
        // Exercise the real activation/rollback path with denied ETW permission and simulated UAC refusal.
        struct PermissionDialog final : wxModalDialogHook {
            int answer = wxID_CANCEL;
            int calls = 0;
            int Enter(wxDialog* dialog) override {
                auto prompt = dynamic_cast<wxMessageDialog*>(dialog);
                require(prompt != nullptr);
                ++calls;
                if (prompt->GetMessage().Contains("QuotaCollector.exe")) {
                    require(calls == 1 && prompt->GetMessage().Contains("Without installation"));
                    return answer;
                }
                if (prompt->GetMessage().Contains("Run it once"))
                    return wxID_YES;
                require(prompt->GetMessage().Contains("cancelled"));
                return wxID_OK;
            }
        } permission;
        permission.Register();
        frame->profile().adapter = "{01234567-89AB-CDEF-0123-456789ABCDEF}";
        for (int answer : {wxID_CANCEL, wxID_YES, wxID_NO}) {
            permission.answer = answer;
            permission.calls = 0;
            require(!frame->applyMonitoring(frame, "sync.exe", true, true));
            require(permission.calls == (answer == wxID_CANCEL ? 1 : answer == wxID_YES ? 2 : 3));
            require(frame->testAttempts == (answer == wxID_NO ? 2 : 0));
            require(!frame->prefs.trafficLog && !frame->prefs.appLog && frame->prefs.appRules.empty());
            require(!frame->monitorBusy && frame->appAdapter.empty() && !frame->appWriter);
            frame->monitorTick();
            require(!frame->collector.drain().running && !frame->prefs.appLog);
        }
        // No adapter yet: the choice must still be offered before trying to collect.
        frame->profile().adapter.clear();
        const auto savedNetwork = frame->profile().network;
        frame->profile().network.clear();
        const auto savedAdapter = frame->trafficAdapter;
        frame->trafficAdapter.clear();
        permission.answer = wxID_CANCEL;
        permission.calls = 0;
        frame->testAttempts = 0;
        require(!frame->applyMonitoring(frame, "", true, true));
        require(permission.calls == 1 && !frame->testAttempts && !frame->prefs.appLog);
        frame->profile().network = savedNetwork;
        frame->trafficAdapter = savedAdapter;
        frame->profile().adapter.clear();
        permission.Unregister();
        auto& s = frame->state;
        frame->ip = "192.0.2.1";
        s.trusted = s.reachable = s.authenticated = s.ownerKnown = true;
        s.email = frame->profile().username;
        s.devicesKnown = s.devicesRead = true;
        s.maxDevices = 5;
        Result r;
        frame->profile().username = "Master";
        s.authenticated = false;
        require(frame->trafficAccountKey().empty());
        s.authenticated = true;
        s.devices = {{2, "192.0.2.2"}};
        struct EditList final : wxModalDialogHook {
            int Enter(wxDialog* dialog) override {
                if (dialog->GetTitle() == "General settings") {
                    dialog->CallAfter([dialog] {
                        auto tabs = wxDynamicCast(dialog->GetChildren().GetFirst()->GetData(), wxNotebook);
                        require(tabs);
                        auto page = tabs->GetPage(0);
                        for (auto child : page->GetChildren()) {
                            if (auto box = wxDynamicCast(child, wxCheckBox);
                                box && box->GetLabel() == "Notify when new devices connect")
                                box->SetValue(true);
                        }
                        click(findButton(page, "Whitelist"));
                        click(dialog->FindWindow(wxID_OK));
                    });
                    return wxID_NONE;
                }
                if (dialog->GetTitle() == "Whitelist") {
                    dialog->CallAfter([dialog] {
                        click(findButton(dialog, "Choose from connected devices"));
                        dialog->EndModal(wxID_OK);
                    });
                    return wxID_NONE;
                }
                if (dialog->GetTitle() == "Add to whitelist") {
                    for (auto child : dialog->GetChildren())
                        if (auto text = wxDynamicCast(child, wxTextCtrl))
                            text->ChangeValue("Bridge");
                    return wxID_OK;
                }
                return wxID_CANCEL;
            }
        } editor;
        editor.Register();
        frame->prefsDialog();
        editor.Unregister();
        require(frame->prefs.notifyDevices && !frame->prefs.trafficLog && !frame->refreshPending);
        require(frame->prefs.whitelists.at(frame->trafficAccountKey()).at("192.0.2.2") == "Bridge");
        require(loadSettings(configPath()).whitelists == frame->prefs.whitelists);
        s.devices.clear();
        frame->trafficUpdate(&r);
        s.devices = {{1, frame->ip}, {2, "192.0.2.2"}, {3, "192.0.2.3", "2026-12-25T14:32:00Z"}};
        frame->trafficUpdate(&r);
        require(frame->testDeviceAlert.Contains("192.0.2.3") && frame->testDeviceAlert.Contains("3 of 5") &&
                frame->testDeviceAlert.Contains("2026-12-25 14:32 UTC") &&
                !frame->testDeviceAlert.Contains("192.0.2.2"));
        require(!frame->trafficWriter && !fs::exists("TrafficLogs"));
        frame->testDeviceAlert.clear();
        auto devices = s.devices;
        s.devices.clear();
        s.ownerKnown = false;
        frame->trafficUpdate(&r);
        s.ownerKnown = true;
        s.devices = devices;
        frame->trafficUpdate(&r);
        require(frame->testDeviceAlert.empty());
        frame->nameTarget = s.devices.back();
        std::promise<std::string> delayed;
        frame->nameLookup = delayed.get_future();
        s.devices.back().id = 11;
        frame->renderLists();
        delayed.set_value("OLD-PC");
        frame->updateDeviceNames();
        require(frame->computerNames.empty());
        frame->computerNames[2] = {"192.0.2.2", "BRIDGE-PC"};
        frame->nameTarget = s.devices.back();
        std::promise<std::string> resolved;
        frame->nameLookup = resolved.get_future();
        resolved.set_value("CAPTAIN-PC");
        frame->updateDeviceNames();
        require(frame->devices->GetItemText(1) == "Bridge");
        require(frame->devices->GetItemText(2) == "CAPTAIN-PC" && frame->devices->GetToolTipText().empty());
        frame->prefs.trafficLog = true;
        frame->trafficUpdate();
        frame->toggle();
        frame->ru = true;
        s.devices.pop_back();
        frame->trafficUpdate(&r);
        require(frame->testDeviceAlert.empty());
        s.devices.push_back({4, "192.0.2.3", "2026-12-25T14:35:00Z"});
        frame->trafficUpdate(&r);
        require(frame->testDeviceAlert.Contains(W("Новое устройство")) &&
                frame->testDeviceAlert.Contains("25.12.2026 14:35 UTC"));
        require(!frame->IsShown() && frame->prefs.compact && frame->testNameRequests == 0);
        frame->updateDeviceNames();
        require(frame->testNameRequests == 1 && frame->nameLookup.valid());
        frame->updateDeviceNames();
        frame->updateDeviceNames();
        require(frame->testNameRequests == 1 && frame->computerNames.at(4).name == "TEST-PC");
        // Keep the same adapter and simulate profile changes without starting ETW or contacting Dualog.
        frame->prefs.appLog = true;
        frame->appAdapter = frame->profile().adapter = "{01234567-89AB-CDEF-0123-456789ABCDEF}";
        s.connected = true;
        frame->trafficUpdate();
        const auto first = frame->appAccount;
        auto scope = [&] { return frame->appTimeline.at(std::time(nullptr) + 1, 1); };
        require(!first.key.empty() && scope() == first);
        auto alternate = frame->profile();
        alternate.username = "other@example.invalid";
        frame->prefs.profiles.push_back(alternate);
        frame->prefs.active = 1;
        s.authenticated = false;
        frame->trafficUpdate();
        require(frame->appAccount.key.empty() && scope().key.empty());
        s.authenticated = true;
        s.email = alternate.username;
        frame->trafficUpdate();
        require(scope().label == alternate.username && scope().key != first.key);
        s.foreign = true;
        frame->trafficUpdate();
        require(scope().key.empty());
        s.foreign = false;
        frame->prefs.active = 0;
        s.email = first.label;
        frame->trafficUpdate();
        require(scope() == first && frame->appAdapter == frame->profile().adapter);
        frame->appAdapter.clear();
        frame->prefs.appLog = false;
        frame->prefs.trafficLog = false;
        frame->trafficUpdate();
        s.devices.push_back({5, "192.0.2.4"});
        frame->updateDeviceNames();
        require(frame->testNameRequests == 1);
        frame->trafficUpdate(nullptr, true);
        require(!frame->job.valid());
        delete frame;
        frame = nullptr;
        std::string log;
        for (const auto& item : fs::directory_iterator("TrafficLogs")) {
            std::ifstream input(item.path(), std::ios::binary);
            log.append(std::istreambuf_iterator<char>(input), std::istreambuf_iterator<char>());
        }
        require(log.find(";Start;") != std::string::npos && log.find(";Stop;") != std::string::npos &&
                log.find(";DevicesChanged;") != std::string::npos &&
                log.find("192.0.2.2=Bridge") != std::string::npos &&
                log.find("192.0.2.2=BRIDGE-PC") != std::string::npos &&
                log.find(";NameResolved;") != std::string::npos &&
                log.find("192.0.2.3=TEST-PC") != std::string::npos);
        clearTrafficLogs("TrafficLogs");
        fs::remove("TrafficLogs");

        // Successful activation starts CSV logging. Keep this separate from the alerts-only test.
        Preferences launchPrefs;
        launchPrefs.language = 1;
        launchPrefs.autoProfile = launchPrefs.notify = false;
        launchPrefs.current().adapter = "{01234567-89AB-CDEF-0123-456789ABCDEF}";
        frame = new Frame(std::move(launchPrefs), false, true);
        frame->session = std::make_shared<Session>(frame->profile());
        frame->pending = Action::Tick;
        frame->state.connected = frame->state.ownerKnown = true;
        frame->state.sessionId = 123;
        Result unplugged;
        unplugged.source = frame->session;
        unplugged.adapterUnavailable = unplugged.snap.error = true;
        unplugged.snap.message = "Selected network adapter unavailable";
        const auto beforeCable = warnings();
        frame->apply(unplugged);
        require(frame->state.message == "Waiting for the selected network adapter" && warnings() == beforeCable);
        frame->apply(unplugged);
        frame->apply(unplugged);
        require(warnings() == beforeCable + 1);
        frame->state = {};
        frame->cancelSession();
        permission.Register();
        const auto savedPrefs = frame->prefs;
        auto checkLaunch = [&](TaskStatus task, DWORD directError, int prompts, int attempts,
                               const wxString& method) {
            frame->testTask = task;
            frame->testDirectError = directError;
            frame->testAdminError = ERROR_SUCCESS;
            frame->testAttempts = permission.calls = 0;
            permission.answer = frame->testInstallSuccess ? wxID_YES : wxID_NO;
            require(frame->applyMonitoring(frame, "", true, true));
            require(frame->appRunning && frame->appStatus == W("Running • ") + method);
            require(frame->testAttempts == attempts && permission.calls == prompts);
            require(frame->applyMonitoring(frame, "mail.exe", true, true));
            require(frame->testAttempts == attempts && permission.calls == prompts);
            require(frame->applyMonitoring(frame, "", false, true));
            require(!frame->appRunning && frame->appStatus == "Off");
            frame->prefs = savedPrefs;
            saveSettings(frame->prefs, configPath());
        };
        checkLaunch(TaskStatus::Missing, ERROR_SUCCESS, 1, 1, "Built-in");
        checkLaunch(TaskStatus::Missing, ERROR_ACCESS_DENIED, 2, 2, "Built-in (run as administrator)");
        checkLaunch(TaskStatus::Disabled, ERROR_SUCCESS, 0, 1, "Built-in");
        checkLaunch(TaskStatus::Enabled, ERROR_SUCCESS, 0, 0, "Task Scheduler");
        frame->testInstallSuccess = true;
        checkLaunch(TaskStatus::Missing, ERROR_SUCCESS, 1, 0, "Task Scheduler");
        permission.Unregister();
        delete frame;
        frame = nullptr;
        clearTrafficLogs("TrafficLogs");
        fs::remove("TrafficLogs");
        fs::remove(configPath());
        fs::remove("gui.log");
        fs::current_path(before);
        require(fs::remove(root));
    }

    void recordUpgradeSample() {
        // The test profile is login-blocked. Supply the two verified snapshots without network access.
        require(frame->profile().loginBlocked() && !frame->job.valid());
        auto& s = frame->state;
        if (restarted && !compact) {
            // Windows has launched the client, but the Wi-Fi adapter is still unavailable.
            Result unavailable;
            frame->trafficUpdate(&unavailable);
            require(frame->restartSample && !frame->restartSample->session);
        }
        s.trusted = s.reachable = s.authenticated = s.connected = s.ownerKnown = true;
        s.carrierRead = s.volumeEnabled = s.quotaRead = s.quotaKnown = true;
        s.sessionId = 33;
        s.carrierId = 17;
        s.email = "test@example.invalid";
        s.used = restarted ? 15 : 12;
        s.limit = 1000;
        s.resetUtc = "2099-01-01T00:00:00Z";
        frame->ip = "192.0.2.1";
        Result r;
        r.physicalAdapter = "{A}";
        r.counters = {"Test", "{A}", "", 10000000, 2000000, true, 17};
        r.trafficUtc = std::time(nullptr);
        r.trafficElapsed = Id(GetTickCount64() / 1000);
        if (restarted) {
            require(frame->restartSample.has_value());
            if (compact)
                r.counters.received += 2618038;
            else {
                r.counters.received = 2728116;
                r.counters.sent = 2761378;
                ++r.counters.addressCreated;
                ++s.sessionId;
            }
        } else if (!compact) {
            r.trafficElapsed += 90000; // previous Windows boot
            r.trafficUtc -= 115;
        }
        if (restarted && compact) {
            s.loggedOut = false;
            frame->prefs.appLog = true;
            frame->profile().adapter = r.physicalAdapter;
            frame->monitorApps();
            require(frame->startupApps.waiting());
            r.trafficUtc = std::time(nullptr);
            r.trafficElapsed = Id(GetTickCount64() / 1000);
            AppBatch batch;
            batch.flows.push_back({"example.exe", "", "", 3221, 517, r.trafficUtc / 60 * 60, r.trafficUtc});
            frame->startupApps.drain(frame->appMinutes, std::move(batch), {}, r.trafficUtc,
                                     frame->appTimeline, frame->appNetworks, frame->appSubnets);
        }
        frame->trafficUpdate(&r);
        require(!frame->restartSample && frame->traffic.checkpoint().has_value());
        if (restarted && compact) {
            require(frame->appWriter != nullptr && !frame->startupApps.waiting());
            frame->flushApps(INT64_MAX);
            frame->appWriter->finish();
            require(!frame->appWriter->takeError());
            frame->appWriter.reset();
            frame->prefs.appLog = false;
            const auto report = readApps(trafficLogDirectory(), {r.trafficUtc / 86400 * 86400},
                                         frame->trafficAccountKey());
            require(report.adapterKnown && report.quotaKnown && report.adapterMB == 2.618038 && report.quotaMB == 3);
            require(report.totals.contains("example.exe") && report.totals.at("example.exe").counted() == 3738);
            require(readApps(trafficLogDirectory(), {r.trafficUtc / 86400 * 86400}).totals.at("example.exe").counted() == 3738);
        }
        if (restarted && !compact) {
            r.trafficElapsed += 60;
            r.trafficUtc += 60;
            r.counters.received += 7558611;
            s.used += 11.2;
            frame->trafficUpdate(&r);
        }
    }

    void success() {
        require(frame->IsShownOnScreen());
        require(restarted && frame->book->GetSelection() == 4 && frame->prefs.compact == compact);
        require(frame->prefs.resumeVersion.empty() && frame->prefs.resumeTab == -1 &&
                frame->prefs.resumeSettings == -1 && !frame->updatePanel->IsShown());
        std::ofstream("restored.txt") << QUOTA_VERSION << (compact ? " compact log" : " full log general");
        frame->quit();
    }

    int Enter(wxDialog* dialog) override {
        if (auto message = wxDynamicCast(dialog, wxMessageDialog)) {
            require(compact && message->GetMessage().Contains(W("Остаток квоты неизвестен")));
            return ++confirmations == 1 ? wxID_NO : wxID_YES;
        }
        trace("Dialog " + S(dialog->GetTitle()));
        if (dialog->GetTitle() == "General settings") {
            auto tabs = wxDynamicCast(dialog->GetChildren().GetFirst()->GetData(), wxNotebook);
            require(!compact && tabs && tabs->GetSelection() == 0);
            dialog->CallAfter([this, dialog, tabs] {
                require(dialog->IsModal() && dialog->IsShown());
                auto bounds = wxDisplay(dialog).GetClientArea();
                auto size = dialog->FromDIP(wxSize(575, 440));
                size.DecTo(bounds.GetSize());
                const wxRect expected(bounds.GetPosition() + wxPoint((bounds.width - size.x) / 3,
                                                                      (bounds.height - size.y) / 3), size);
                if (restarted) {
                    require(frame->prefs.dialogs.contains("update"));
                    require(frame->prefs.dialogs.contains("settings"));
                    require(dialog->GetRect() == expected);
                    dialog->EndModal(wxID_CANCEL);
                    frame->CallAfter([this] { success(); });
                } else {
                    dialog->SetSize(expected, wxSIZE_ALLOW_MINUS_ONE);
                    click(findButton(tabs->GetPage(0), "Check now"));
                    require(dialog->IsModal());
                }
            });
        } else {
            require(!restarted && dialog->GetTitle() == W(compact ? "Доступно обновление" : "Update available"));
            dialog->CallAfter([this, dialog] {
                require(dialog->IsModal());
                if (!compact) {
                    auto parent = wxDynamicCast(dialog->GetParent(), wxDialog);
                    require(parent && parent->IsModal());
                }
                wxString notes;
                for (auto child : dialog->GetChildren())
                    if (auto text = wxDynamicCast(child, wxTextCtrl))
                        notes = text->GetValue();
                notes.Replace("\r", "");
                trace(S(notes));
                require(notes == W(compact ? "v1.0.0.13\n• Новое\n\nv1.0.0.12\n• Второе\n\nv1.0.0.11\n• Первое"
                                           : "v1.0.0.13\n• Latest\n\nv1.0.0.12\n• Middle\n\nv1.0.0.11\n• First"));
                require(loadSettings(configPath()).availableVersion == "1.0.0.13");
                auto start = findButton(dialog, W(compact ? "Скачать и перезапустить" : "Download and restart"));
                if (compact) {
                    auto& s = frame->state;
                    s.connected = s.trusted = s.reachable = s.authenticated = s.ownerKnown = true;
                    s.quotaKnown = false;
                    click(start);
                    require(confirmations == 1 && !frame->downloading.valid());
                }
                click(start);
                require(!compact || (confirmations == 2 && frame->downloading.valid()));
            });
        }
        return wxID_NONE;
    }

public:
    bool OnInit() override {
        std::vector<std::wstring> args;
        for (int i = 0; i < argc; ++i)
            args.emplace_back(argv[i]);
        if ((code = RunUpdateMode(args)))
            return true;
        if (argc == 4 && args[1] == L"--check-subnet") {
            const auto subnets = currentNetworks(S(wxString(args[2])));
            code = subnets.Index(wxString(args[3])) == wxNOT_FOUND ? 1 : 0;
            return true;
        }
        if (argc == 2 && args[1] == L"--check-gauge") {
            Preferences p;
            p.current().username = "demo@example.org";
            frame = new Frame(std::move(p), true, true);
            frame->Show();
            for (int mode = 0; mode < 2; ++mode) {
                auto bar = mode ? frame->smallGauge : frame->gauge;
                const auto size = frame->GetSize();
                for (int extra : {0, 420, 70, 0}) {
                    frame->SetSize(size + wxSize(extra, 0));
                    frame->Layout();
                    wxYieldIfNeeded();
                    bar->Update();
                    const auto width = bar->GetClientSize().x;
                    const auto filled = int(frame->fill * width + 0.5);
                    require(filled > 0 && filled < width);
                    wxClientDC dc(bar);
                    wxColour pixel;
                    for (int x = 0; x < width; ++x) {
                        require(dc.GetPixel(x, bar->GetClientSize().y / 2, &pixel));
                        require(pixel == (x < filled ? frame->fillColor : wxColour("#DDE5E9")));
                    }
                }
                frame->toggle();
            }
            delete frame;
            code = 0;
            return true;
        }
        if (argc == 2 && args[1] == L"--traffic") {
            testTraffic();
            code = 0;
            return true;
        }
        if (argc == 2 && args[1] == L"--stress") {
            struct Dismiss final : wxModalDialogHook {
                int Enter(wxDialog*) override { return wxID_NO; }
            } hook;
            hook.Register();
            Preferences p;
            p.profiles = {Profile{}};
            p.active = 0;
            p.autoProfile = p.logFile = false;
            frame = new Frame(std::move(p), true, true);
            frame->simulate(Action::Login, {}, false);
            frame->book->SetSelection(4);
            frame->filter->SetStringSelection("DEBUG");
            frame->manualCheck = true;
            UpdateInfo available;
            available.version = "9.0.0.1";
            available.size = 2000000;
            for (int i = 0; i < 1000; ++i) {
                for (int j = 0; j < 30; ++j)
                    frame->debugLog->add("GET Internet/Quota/Carrier HTTP=200 ms=25");
                frame->flushDebug();
                frame->refreshView();
                frame->offerUpdate(frame, available);
                if (i % 10 == 0)
                    wxYieldIfNeeded();
            }
            require(frame->logRows.size() >= 30000 && frame->history.size() >= 30000);
            hook.Unregister();
            delete frame;
            code = 0;
            return true;
        }
        restarted = argc == 4 && args[1] == L"--quota-update-cleanup";
        require(std::filesystem::exists("fixture.zip"));
        if (std::filesystem::exists("manual.test")) {
            require(restarted || argc == 1);
            auto settings = loadSettings(configPath());
            settings.autoProfile = settings.startup = settings.logFile = false;
            settings.frequency = 0;
            if (!settings.language)
                settings.language = 2;
            settings.profiles = {Profile{}};
            settings.active = 0;
            settings.current().loggedOut = true;
            settings.current().name = "Local update test";
            settings.current().server = "127.0.0.1";
            frame = new Frame(std::move(settings), false, true, restarted);
            SetTopWindow(frame);
            frame->timer.Start(250);
            frame->Show();
            return true;
        }
        require(restarted || (argc == 2 && args[1] == L"--test-upgrade"));
        compact = std::filesystem::exists("compact.test");
        auto p = restarted ? loadSettings(configPath()) : Preferences{};
        p.autoProfile = p.startup = p.logFile = false;
        p.frequency = 0;
        p.hideUpdateDialog = true;
        p.language = compact ? 2 : 1;
        p.profiles = {Profile{}};
        p.active = 0;
        p.current().loggedOut = true;
        p.trafficLog = true;
        p.current().trusted = "test-ship";
        p.current().username = "test@example.invalid";
        if (!restarted)
            clearTrafficLogs(trafficLogDirectory());
        if (!restarted && compact)
            p.availableVersion = "1.0.0.13";
        Register();
        registered = true;
        frame = new Frame(std::move(p), false, true, restarted);
        recordUpgradeSample();
        SetTopWindow(frame);
        frame->ShowWithoutActivating();
        trace("Frame initialized");
        frame->timer.Start(100);
        if (!restarted) {
            frame->book->SetSelection(4);
            frame->CallAfter([this] {
                if (compact) {
                    frame->toggle();
                    require(frame->reviewUpdate->IsShownOnScreen());
                    click(frame->reviewUpdate);
                } else {
                    frame->prefsDialog();
                    trace("Settings closed");
                }
            });
        } else if (compact) {
            frame->CallAfter([this] { success(); });
        }
        return true;
    }
    int OnRun() override { return code ? *code : wxApp::OnRun(); }
    int OnExit() override {
        if (registered)
            Unregister();
        return wxApp::OnExit();
    }
};
} // namespace quota
wxIMPLEMENT_APP(quota::UpgradeTestApp);
