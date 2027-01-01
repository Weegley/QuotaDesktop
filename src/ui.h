#pragma once
#include <wx/wx.h>
#include <wx/notebook.h>
#include <wx/listctrl.h>
#include <wx/taskbar.h>
#include <wx/display.h>
#include <wx/clipbrd.h>
#include <wx/scrolwin.h>
#include "settings.h"
#include "app_usage.h"
#include "collector_task.h"
#include "platform.h"
#include "update.h"
#include <future>
#include <atomic>
#include <deque>
#include <mutex>
#include <algorithm>
#include <fstream>

namespace quota {
using namespace std::chrono_literals;
using Clock = std::chrono::steady_clock;
inline wxString W(const std::string& s) {
    return wxString::FromUTF8(s);
}
inline std::string S(const wxString& s) {
    return s.ToStdString(wxConvUTF8);
}
wxString winError(unsigned long code);
inline wxString value(const std::string& s) {
    return s.empty() ? W("—") : W(s);
}
inline wxString duration(int t) {
    return t < 0 ? W("—") : wxString::Format("%02d:%02d:%02d", t / 3600, t / 60 % 60, t % 60);
}
inline wxString quotaCountdown(int seconds, bool russian) {
    constexpr int day = 24 * 60 * 60;
    if (seconds <= day)
        return duration(seconds);
    return wxString::Format("%d", seconds / day) + (russian ? W(" дн. ") : W("d ")) + duration(seconds % day);
}
inline wxString downloadStatus(std::uint64_t bytes, std::uint64_t total, bool russian) {
    // Release metadata guarantees a non-zero size of at most 64 MiB.
    return wxString::Format("%d%%   %.2f / %.2f ", int(bytes * 100 / total), bytes / 1000000.,
                            total / 1000000.) + W(russian ? "МБ" : "MB") +
           (bytes == total ? W(russian ? "   Проверка…" : "   Verifying…") : wxString{});
}
inline wxString now() {
    return wxDateTime::Now().Format("%H:%M:%S");
}
inline wxBoxSizer* row(wxSizer* parent) {
    auto r = new wxBoxSizer(wxHORIZONTAL);
    parent->Add(r, 0, wxEXPAND | wxTOP | wxBOTTOM, 4);
    return r;
}
inline wxStaticText* label(wxWindow* p, wxSizer* z, const wxString& text, bool bold = false, int stretch = 0) {
    auto w = new wxStaticText(p, wxID_ANY, text, wxDefaultPosition, wxDefaultSize,
                              wxST_NO_AUTORESIZE | wxST_ELLIPSIZE_END);
    if (bold)
        w->SetFont(w->GetFont().Bold());
    w->SetMinSize({stretch ? 1 : -1, w->GetCharHeight() + 5});
    z->Add(w, stretch, wxALIGN_CENTER_VERTICAL | wxRIGHT, 5);
    return w;
}
inline wxButton* button(wxWindow* p, wxSizer* z, wxString text, std::function<void()> f, int stretch = 0) {
    auto b = new wxButton(p, wxID_ANY, text);
    z->Add(b, stretch, wxRIGHT, 4);
    b->Bind(wxEVT_BUTTON, [f](wxCommandEvent&) { f(); });
    return b;
}
inline wxCheckBox* check(wxWindow* p, wxSizer* z, wxString text, bool on) {
    auto w = new wxCheckBox(p, wxID_ANY, text);
    w->SetValue(on);
    z->Add(w, 1, wxALIGN_CENTER_VERTICAL | wxRIGHT, 5);
    return w;
}
// Workers never touch wx controls or retain a pointer to the frame.
std::string logTimestamp();
struct DebugLog {
    std::mutex mutex;
    using Batch = std::deque<std::pair<int, std::string>>;
    Batch lines;
    void add(std::string text, int level = 4);
    Response request(Client& client, const std::string& method, const std::string& path,
                     const std::string& body = {}, const std::function<bool()>& cancelled = {});
};
std::optional<ULONGLONG> sleepTimeMs();
struct Session {
    std::atomic_bool cancelled = false, wake = false;
    std::atomic<Id> beforeSleep = 0;
    // Only the worker updates the sleep counter and touches Core during a request.
    std::optional<ULONGLONG> sleepMs;
    bool wakePending(std::optional<ULONGLONG> current);
    bool consumeWake(std::optional<ULONGLONG> current);
    Core core;
    Client http;
    Clock::time_point wifiRetry{};
    // Used only on the GUI thread, once per completed check.
    enum class Notice { None, Connected, Restored, WakeRestored, Pending, Lost };
    Id pendingLoss = 0, pendingStop = 0;
    bool wakeLoginPending = false;
    Notice connectionNotice(const Snapshot& old, const Snapshot& current);
    explicit Session(const Profile& p) : http(p.server, p.adapter, p.ssid, p.disableKeepAlive) {}
};
struct ProfileRemoval {
    int index;
    Device expected;
    bool confirmed(int active, const std::string& ip, const Snapshot& s) const {
        return index == active && expected.id && expected.id == s.acceptedStop && !expected.ip.empty() &&
               expected.ip == ip && !s.error && s.reachable && s.trusted && s.authenticated &&
               s.ownerKnown && !s.foreign && !s.connected;
    }
};
struct Result {
    std::optional<ProfileRemoval> removal;
    std::shared_ptr<Session> source;
    Snapshot snap;
    std::string ip, remote, reason, network, physicalAdapter;
    bool connectAfterLogin = false;
    bool resumed = false, adapterUnavailable = false, sleepWork = false;
    TrafficCounters counters;
    Id trafficUtc = 0, trafficElapsed = 0;
    std::map<std::string, std::string> macs;
};
struct SettingsUpdates {
    std::function<void(wxWindow*)> collectorSettings;
    std::string accountKey;
    std::vector<Device> devices;
    std::function<wxString(bool)> check;
    std::optional<UpdateInfo> available;
    std::function<bool(wxWindow*, const UpdateInfo&, int, bool)> offer;
};
bool editOptions(wxWindow*, Preferences&, bool russian, SettingsUpdates&, int page);
void previewHire(wxWindow*, bool);
class Frame;
struct Tray : wxTaskBarIcon {
    Frame& owner;
    explicit Tray(Frame&);
    wxMenu* CreatePopupMenu() override;
};
int showResizable(wxDialog& dialog, const char* key);
class Frame : public wxFrame {
    friend int showResizable(wxDialog&, const char*);
    friend struct Tray;
#ifdef QUOTA_GUI_UPGRADE_TEST
    friend class UpgradeTestApp;
    wxString testDeviceAlert;
    int testNameRequests = 0;
    TaskStatus testTask = TaskStatus::Missing;
    unsigned long testDirectError = ERROR_ACCESS_DENIED, testAdminError = ERROR_CANCELLED;
    int testAttempts = 0;
    bool testInstallSuccess = false;
#endif
    Preferences prefs;
    Profile& profile() { return prefs.current(); }
    std::string trafficAccountKey();
    struct ComputerName {
        std::string ip, name;
    };
    std::map<Id, ComputerName> computerNames;
    std::map<std::string, std::string> peerMacs;
    std::future<std::string> nameLookup;
    Device nameTarget;
    void updateDeviceNames();
    void forgetComputerNames();
    TrafficMonitor traffic;
    void monitorDialog();
    bool appsEnabled() const { return prefs.appLog && prefs.trafficLog; }
    void collectorSettings(wxWindow* parent);
    int collectorConsent(wxWindow* parent, TaskMode action, bool offerDirect=false);
    bool applyMonitoring(wxWindow* parent, const std::string& rules, bool enable, bool excludeLocal);
    bool collectorResult(wxWindow* parent, unsigned long error, bool updating = false);
    void offerCollectorUpdate();
    void monitorTick();
    void monitorApps(bool stop=false, bool elevate=false);
    void flushApps(Id before);
    void compareApps(const TrafficRow&, const AppAccount&);
    void meterCheck();
    std::string monitorAdapter() const;
    Clock::time_point nextMeter{}, nextApps{};
    wxString meterStatus, appStatus;
    CollectorRecovery collectorRecovery;
    ClientWatch clientWatch;
    std::string appAdapter, cachedRules;
    bool cachedLocalServiceTraffic = false;
    std::vector<Exclusion> appFilters;
    DestinationDns appDns;
    AppCollector collector;
    AppMinutes appMinutes;
    StartupApps startupApps;
    Clock::time_point startupDeadline{};
    void finishStartupApps(Id confirmed = 0);
    AppTimeline appTimeline, appNetworks;
    SubnetTimeline appSubnets;
    void observeAppNetwork(Id utc, const std::string& adapter, bool excludeLocal);
    AppAccount appAccount;
    std::unique_ptr<TrafficWriter> appWriter;
    unsigned long appError=0, meterError=0;
    bool meterWaiting = false;
    bool appRunning=false,monitorBusy=false,scheduledCollector=false, elevatedCollector=false;
    std::future<std::pair<unsigned long,MeteredState>> meterRead;
    MeteredState meterRequest;
    Clock::time_point nextMeterNetwork{}, meterMismatchUntil{};
    std::string meterNetwork;
    std::optional<TrafficCheckpoint> restartSample;
    void finishTraffic();
    std::unique_ptr<TrafficWriter> trafficWriter;
    bool monitoring = false, trafficInterrupted = false;
    std::string trafficAdapter;
    std::string verifiedAccount, verifiedLogin;
    Clock::time_point trafficErrorAfter{};
    void trafficUpdate(const Result* result = nullptr, bool stop = false, bool fallback = false);
    void trafficTimer();
    void alertDevices(const std::vector<Device>& additions);
    void trafficError();
    bool refreshPending = false;
    bool demo, testing, ru = false, closing = false, modal = false, dirty = false;
    wxTimer timer{this};
    wxRect placedRect;
    std::unique_ptr<Tray> tray;
    wxIcon icon;
    HWND helpButton = nullptr;
    bool helpOpen = false;
    void positionHelp();
    void helpMenu();
    wxString lastTip, updated, probeInfo;
    std::shared_ptr<Session> session;
    std::future<Result> job;
    Clock::time_point suspendUntil{};
    HPOWERNOTIFY powerEvents = nullptr;
    bool sleepPending = false;
    bool resumeSeen = false;
    std::optional<ULONGLONG> lastResumeBias;
    void beginSleep();
    void resumeSleep(bool automatic);
    void suspendInternet();
    std::future<int> profileCheck;
    bool startupCheck = false, manualProfile = false;
    int checkingProfile = -1;
    Clock::time_point nextProfileProbe{};
    std::future<std::optional<UpdateInfo>> checking;
    std::shared_ptr<PartialUpdate> partialUpdate = std::make_shared<PartialUpdate>();
    std::future<std::function<void()>> downloading;
    bool offerOpen = false, discardUpdate = false;
    bool manualCheck = false;
    Clock::time_point tick{}, scan{}, retryCheck{};
    std::string ip, remote, networkKey, secret, nextSecret;
    Snapshot state;
    Action pending = Action::Tick;
    std::optional<Device> logoutIntent;
    wxPanel *root{}, *mini{}, *updatePanel{};
    wxStaticText* updateLabel{};
    wxButton* reviewUpdate{};
    void showUpdateStatus();
    wxNotebook* book{};
    wxStaticText *headline{}, *detail{}, *footer{}, *address{}, *account{}, *conditions{}, *usage{}, *estimate{},
        *reset{}, *sessionTime{}, *renewTime{}, *last{}, *small{}, *smallTime{}, *deviceTitle{};
    wxPanel *gauge{}, *smallGauge{};
    wxColour fillColor;
    double fill = -1;
    wxCheckBox *pin{}, *autoScroll{};
    wxButton *mode{}, *connect{}, *disconnect{}, *renew{}, *quick{}, *miniRenew{}, *loginButton{}, *logout{}, *change{},
        *wallet{}, *mail{}, *kick{}, *refresh{}, *readStats{};
    wxTextCtrl *profileSummary{}, *logView{};
    wxChoice *profiles{}, *filter{};
    wxListCtrl *devices{}, *totals{}, *days{};
    struct LogEntry {
        Clock::time_point added;
        int level;
        std::string line;
    };
    std::deque<LogEntry> history;
    // deque end insertions preserve references. Remove the index entry before expiring its row.
    std::deque<const LogEntry*> logRows;
    wxButton *olderLog{}, *newerLog{};
    static constexpr size_t logPageSize = 1000;
    size_t logEnd = 0; // Zero follows the newest page.
    int logFilter = -1;
    void addLog(int level, std::string line, Clock::time_point added = Clock::now());
    void showLogPage();
    std::string logText() const;
    std::shared_ptr<DebugLog> debugLog = std::make_shared<DebugLog>();
    void flushDebug();
    Clock::time_point checkStarted{}, downloadStarted{};
    Id sampleCarrier = 0, selectedCarrier = 0;
    bool usagePending = false;
    Clock::time_point nextUsage{};
    bool usageDue(Clock::time_point now) const;
    UsageReport historyReport;
    std::future<UsageReport> historyJob;
    std::shared_ptr<std::atomic_bool> historyStop;
    const std::vector<Carrier>& usageRows() const { return demo ? state.carriers : historyReport.carriers; }
    void cancelHistory(bool forget);
    void startHistory();
    void pollHistory();
    bool dispatchUsage();
    wxStaticText *dailyTitle{}, *dailyUpdated{}, *dailyNote{};
    wxString dailyMessage;
    std::string samplePeriod;
    double sampleUsed = 0;
    Clock::time_point sampleStart{};
    wxString T(const char* en, const char* rus) const { return W(ru ? rus : en); }
    bool busy() const { return job.valid() || logoutIntent.has_value() || closing; }
    bool ready() {
        if (job.valid() && !modal && pending == Action::Tick && job.wait_for(0s) == std::future_status::ready) {
            modal = true;
            auto result = job.get();
            modal = false;
            tick = Clock::now() + 1s;
            apply(std::move(result));
        }
        if (!busy())
            return true;
        wxBell();
        return false;
    }
    bool own() const {
        return state.reachable && state.trusted && state.authenticated && state.ownerKnown && !state.foreign;
    }
    bool ask(wxString msg) {
        return wxMessageBox(msg, "Quota Desktop", wxYES_NO | wxNO_DEFAULT | wxICON_WARNING, this) == wxYES;
    }
    void tell(wxString msg) { wxMessageBox(msg, "Quota Desktop", wxOK | wxICON_INFORMATION, this); }
    void save();
    void cancelSession();
    void bindProfileFields();
    void build();
    void loadProfile(bool manual = true);
    enum class ProfileAction { Create, Copy, Edit };
    bool profileDialog(ProfileAction action);
    void finishProfileCheck();
    void position(bool keepLocation = false);
    void layoutTests();
    void capture();
    void toggle();
    void refreshView();
    void renderLists();
    void renderUsage();
    void renderDays(long index);
    void renderLog();
    void record(int level, wxString text);
    void notify(int bit, wxString text);
    void updateTray(wxString title, int percent, wxColour color, const wxString& quota);
    void prefsDialog(int page = 0);
    void removeData(bool all);
    void testServer(bool login, bool connectAfterLogin = false);
    void deleteProfile();
    void eraseProfile();
    void signOut();
    void confirmLogout(Device expected, bool stop, bool forget);
    void dispatchLogout();
    void password();
    void disconnectDevice();
    void report();
    void updates(bool manual);
    void updatePoll();
    std::optional<UpdateInfo> finishUpdateCheck();
    bool settingsCheck = false, settingsOpen = false;
    int restartPage = -1, pendingSettings = -1;
    void reopenSettings();
    std::string restartVersion;
    enum class DownloadGate { Allow, ConfirmTraffic, Limit, Owner, Renewal };
    DownloadGate downloadGate() const;
    void offerUpdate(wxWindow* parent, const UpdateInfo& info, int page = -1, bool unsaved = false);
    void showAbout();
    void portal(bool webmail);
    void copy(wxString text);
    void writeFile(bool csv);
    enum class FollowUp { None, Connect, DeleteProfile };
    void run(Action a, Device target = {}, bool stop = true, FollowUp follow = FollowUp::None);
    void poll();
    void apply(Result result);
    void scanNetwork(bool initial);
    std::string demoConnectedUser;
    void simulate(Action a, Device target, bool stop, bool connectAfterLogin = false);
    void quit();
    wxString sizeText(double mb, int gbDecimals = 3);
    wxPanel* quotaBar(wxWindow*, int);
    WXLRESULT MSWWindowProc(WXUINT, WXWPARAM, WXLPARAM) override;

public:
    Frame(Preferences p, bool demoMode, bool test, bool afterUpdate = false, bool recovered = false);
    void restore();
    void selfTest();
};
} // namespace quota
