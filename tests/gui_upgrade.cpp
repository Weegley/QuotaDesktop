// Local, opt-in end-to-end test. Never linked into the portable application.
#include "ui.h"
#include <wx/modalhook.h>

namespace quota {
namespace {
void trace(const std::string& event) {
    std::ofstream("gui.log", std::ios::app) << QUOTA_VERSION << " " << event << '\n';
}
void require(bool ok) {
    if (!ok) {
        trace("Assertion failed");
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
                if (restarted) {
                    dialog->EndModal(wxID_CANCEL);
                    frame->CallAfter([this] { success(); });
                } else {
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
        if (!restarted && compact)
            p.availableVersion = "1.0.0.13";
        Register();
        registered = true;
        frame = new Frame(std::move(p), false, true, restarted);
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
