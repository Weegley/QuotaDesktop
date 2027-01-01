#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#include <winsvc.h>
#include <iphlpapi.h>
#include "ui.h"
#include "app_details.h"
#include <wx/msgdlg.h>
#include <objbase.h>
#include <ctime>
#include <wx/dcbuffer.h>
#include "exclusion_dialog.h"
#include <cmath>

namespace quota {
wxString winError(unsigned long code) {
    // Keep diagnostic text consistent across Windows display languages.
    auto result = wxString::Format("Win32 %lu", code);
    wchar_t message[2048]{};
    constexpr DWORD flags = FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS | FORMAT_MESSAGE_MAX_WIDTH_MASK;
    constexpr DWORD english = MAKELANGID(LANG_ENGLISH, SUBLANG_ENGLISH_US);
    if (FormatMessageW(flags, nullptr, code, english, message, static_cast<DWORD>(std::size(message)), nullptr)) {
        wxString detail(message);
        if (!detail.Trim().Trim(false).empty())
            result += "  " + detail;
    }
    return result;
}

namespace {
std::string monitoredNetwork(const std::string& adapter) {
#ifdef QUOTA_GUI_UPGRADE_TEST
    if (adapter == "{A}")
        return "test-network";
#endif
    MIB_IF_ROW2 row{};
    GUID id{};
    if (adapter.size() != 38 || FAILED(CLSIDFromString(W(adapter).wc_str(), &id)) ||
        ConvertInterfaceGuidToLuid(&id, &row.InterfaceLuid) || GetIfEntry2(&row) ||
        row.OperStatus != IfOperStatusUp)
        return {};
    id = row.NetworkGuid;
    wchar_t text[40]{};
    return id != GUID_NULL && StringFromGUID2(id, text, 40) ? S(text) : std::string{};
}
struct UsagePlot {
    int margin, width, top, bottom, divisions, count;
    double step, unit;
    const char* suffix;
    int edge(int slot) const { return margin + slot * width / count; }
    int slotAt(int x) const {
        if (x < margin || x >= edge(count))
            return -1;
        return ((x - margin + 1) * count - 1) / width;
    }
    wxString tick(int index) const { return wxString::Format("%.0f ", step * index / unit) + W(suffix); }
};
UsagePlot usagePlot(wxDC& dc, wxSize size, const AppReport& day) {
    const double peak = double(*std::max_element(day.bars.begin(), day.bars.end()));
    const int h = dc.GetCharHeight();
    UsagePlot plot{0, 0, h / 2 + 2, size.y - h - 6, 4, day.range.count(), 1, 1, "B"};
    plot.divisions = std::clamp((plot.bottom - plot.top) / (h + 3), 1, 4);
    const auto target = std::max(1., peak / plot.divisions);
    const auto magnitude = std::pow(10., std::floor(std::log10(target)));
    for (double multiplier : {1., 2., 5., 10.}) {
        plot.step = multiplier * magnitude;
        if (plot.step >= target)
            break;
    }
    for (auto suffix : {"KB", "MB", "GB", "TB"}) {
        if (plot.step < plot.unit * 1000)
            break;
        plot.unit *= 1000;
        plot.suffix = suffix;
    }
    plot.margin = dc.GetTextExtent(plot.tick(plot.divisions)).x + 8;
    plot.width = std::max(0, size.x - 2 * plot.margin);
    return plot;
}
wxString mbText(uint64_t bytes) {
    return wxString::Format("%.2f", double(bytes) / 1000000.);
}
} // namespace
std::string Frame::monitorAdapter() const {
    const auto& p = prefs.profiles.at(prefs.active);
    if (!p.adapter.empty())
        return p.adapter;
    return trafficAdapter.empty() ? p.network.substr(0, p.network.find('|')) : trafficAdapter;
}
void Frame::meterCheck() {
    auto& p = profile();
    const auto time = Clock::now();
    if (meterRead.valid()) {
        if (meterRead.wait_for(0s) != std::future_status::ready)
            return;
        auto [err, current] = meterRead.get();
        if (p.autoMeter && p.meterOriginal == meterRequest && p.meterOriginal.adapter == monitorAdapter()) {
            if (err && err != meterError)
                debugLog->add("metered initialQuery=" + std::to_string(err));
            if (!err && !sameMeteredNetwork(meterRequest, current))
                err = ERROR_NETWORK_UNREACHABLE;
            // Network and session notifications can trigger extra probes during identification.
            // Give Windows a fixed grace period independent of the number of probes.
            if (err != ERROR_NETWORK_UNREACHABLE)
                meterMismatchUntil = {};
            else if (meterMismatchUntil == Clock::time_point{})
                meterMismatchUntil = time + 3s;
            const bool waiting = err == ERROR_NOT_CONNECTED || time < meterMismatchUntil;
            if (!err && !isMetered(current)) {
                std::string trace;
                err = setMetered(meterRequest, true, &trace);
                debugLog->add("metered enable" + trace + " result=" + std::to_string(err));
                if (!err) {
                    p.meterRestored = std::time(nullptr);
                    save();
                    auto message = T("Metered connection restored", "Лимитное подключение восстановлено");
                    record(1, message);
                    if (p.meterNotify && prefs.notify && tray)
                        tray->ShowBalloon("Quota Desktop", message);
                }
            }
            if (time < meterMismatchUntil)
                nextMeter = meterMismatchUntil;
            if (waiting != meterWaiting || err != meterError)
                debugLog->add("metered check result=" + std::to_string(err) + " waiting=" + std::to_string(waiting));
            meterStatus = waiting ? T("Waiting for the selected network", "Ожидание выбранной сети")
                                  : err ? winError(err) : T("Metered", "Лимитное");
            if (err && !waiting && (err != meterError || meterWaiting))
                record(2, T("Metered connection: ", "Лимитное подключение: ") + meterStatus);
            meterWaiting = waiting;
            meterError = err;
        }
    }
    if (!p.autoMeter || p.meterOriginal.adapter.empty() || p.meterOriginal.adapter != monitorAdapter())
        return;
    if (time >= nextMeterNetwork) {
        nextMeterNetwork = time + 2s;
        auto key = monitoredNetwork(p.meterOriginal.adapter);
        if (!key.empty())
            key = p.meterOriginal.adapter + key;
        if (key != meterNetwork) {
            meterNetwork = std::move(key);
            nextMeter = {};
        }
    }
    if (time < nextMeter)
        return;
    nextMeter = time + 30s;
    meterRequest = p.meterOriginal;
    meterRead = std::async(std::launch::async, [adapter = meterRequest.adapter] {
        MeteredState state;
        auto error = queryMetered(adapter, state);
        return std::make_pair(error, std::move(state));
    });
}
void Frame::compareApps(const TrafficRow& row, const AppAccount& scope) {
    try {
        auto item = appComparison(row, scope);
        if (item.empty())
            return;
        if (!appWriter)
            appWriter = std::make_unique<TrafficWriter>(trafficLogDirectory(), true);
        appWriter->enqueue(std::move(item));
    } catch (...) {
        trafficError();
    }
}
void Frame::flushApps(Id before) {
    while (!appMinutes.empty() && appMinutes.begin()->first.first < before) {
        const auto& minute = appMinutes.begin()->second;
        if (!appWriter)
            appWriter = std::make_unique<TrafficWriter>(trafficLogDirectory(), true);
        appWriter->enqueue(minute.encode(appAdapter));
        if (minute.lost || minute.buffers)
            debugLog->add("app monitor lost=" + std::to_string(minute.lost) +
                          " buffers=" + std::to_string(minute.buffers));
        appMinutes.erase(appMinutes.begin());
    }
}
void Frame::observeAppNetwork(Id utc, const std::string& adapter, bool excludeLocal) {
    auto network = monitoredNetwork(adapter);
    LocalSubnets snapshot;
    if (excludeLocal) {
        snapshot.network = network;
        for (const auto& subnet : currentNetworks(adapter))
            snapshot.ranges.push_back(exclusions("*@" + S(subnet)).front());
        if (network != monitoredNetwork(adapter)) {
            network.clear();
            snapshot = {};
        }
    }
    appNetworks.observe(utc, {network, {}});
    appSubnets.observe(utc, std::move(snapshot));
}
void Frame::finishStartupApps(Id confirmed) {
    const bool waiting = startupApps.waiting();
    if (confirmed && (!waiting || Clock::now() >= startupDeadline || !appsEnabled() ||
                      cachedRules != prefs.appRules || cachedLocalServiceTraffic != prefs.excludeLocalServiceTraffic ||
                      !startupApps.valid(std::time(nullptr), monitoredNetwork(appAdapter))))
        confirmed = 0;
    const bool restored = startupApps.resolve(appMinutes, appTimeline, appNetworks, appSubnets, confirmed,
                                               appAccount, appFilters);
    if (waiting)
        debugLog->add(restored ? "app startup account=restored" : "app startup account=unconfirmed");
}
void Frame::monitorApps(bool stop, bool elevate) {
    if (demo)
        return;
    try {
        const auto target = (!stop && appsEnabled()) ? monitorAdapter() : std::string{};
        const auto utc = Id(std::time(nullptr));
        if (!appAdapter.empty())
            observeAppNetwork(utc, appAdapter, cachedLocalServiceTraffic);
        if (appWriter && appWriter->takeError())
            trafficError();
        const bool rulesChanged =
            cachedRules != prefs.appRules || cachedLocalServiceTraffic != prefs.excludeLocalServiceTraffic;
        const auto nowMs = GetTickCount64();
        if (stop || target.empty() || appAdapter != target || elevate)
            collectorRecovery = {};
#ifndef QUOTA_GUI_UPGRADE_TEST
        if (!stop && appsEnabled()) {
            if (!clientWatch.ensure(nowMs))
                debugLog->add("client watchdog failed to start");
        } else
            clientWatch.stop();
#endif
        const bool retry = collectorRecovery.take(nowMs);
        if (appAdapter != target || elevate || rulesChanged || retry) {
            if (!appAdapter.empty()) {
                if (startupApps.waiting())
                    finishStartupApps();
                const bool restart = appAdapter != target || elevate || retry;
                if (restart)
                    collector.stop();
                auto tail = collector.drain();
                if (!restart && tail.unexpectedExit)
                    collectorRecovery.observe(nowMs, tail, elevatedCollector);
                if (tail.error && tail.error != appError) {
                    record(2, T("Collector stopped: ", "Сборщик остановлен: ") + winError(tail.error));
                    ++tail.lostBuffers;
                }
                // stop() can deliver delayed events from the verified startup window.
                startupApps.drain(appMinutes, std::move(tail), appFilters, utc, appTimeline, appNetworks, appSubnets);
                finishStartupApps();
                // Keep the current minute open across recovery on the same adapter.
                if (!retry || rulesChanged)
                    flushApps(INT64_MAX);
                if (restart) {
                    appAdapter.clear();
                    scheduledCollector = elevatedCollector = false;
                    appRunning = false;
                    appError = 0;
                }
            }
            if (!target.empty() && rulesChanged) {
                appFilters = monitoringExclusions(prefs.appRules, prefs.excludeLocalServiceTraffic);
                cachedLocalServiceTraffic = prefs.excludeLocalServiceTraffic;
                cachedRules = prefs.appRules;
                if (!appAdapter.empty())
                    observeAppNetwork(utc, appAdapter, cachedLocalServiceTraffic);
            }
            if (!target.empty() && appAdapter.empty()) {
#ifdef QUOTA_GUI_UPGRADE_TEST
                const bool scheduled = !elevate && testTask == TaskStatus::Enabled;
#else
                TaskStatus task = TaskStatus::Missing;
                bool changed = false;
                const bool scheduled =
                    !elevate && !collectorTaskStatus(task, &changed) && task == TaskStatus::Enabled;
#endif
                debugLog->add(scheduled ? "collector launch=task"
                              : elevate ? "collector launch=admin"
                                        : "collector launch=user");
                scheduledCollector = scheduled;
                elevatedCollector = elevate;
                appTimeline.select(utc, own() && state.connected ? appAccount : AppAccount{});
                appNetworks = {};
                appSubnets = {};
                observeAppNetwork(utc, target, cachedLocalServiceTraffic);
#ifndef QUOTA_GUI_UPGRADE_TEST
                collector.start(target, elevate, scheduled, scheduled && !changed);
#endif
                appAdapter = target;
                if (restartSample && startupDeadline == Clock::time_point{} && !elevate) {
                    startupDeadline = Clock::now() + 60s;
                    startupApps.begin(utc, *restartSample, target, monitoredNetwork(target));
                }
            }
        }
        if (target.empty()) {
            appDns.reset();
            appFilters.clear();
            cachedRules.clear();
            cachedLocalServiceTraffic = false;
            if (stop || !prefs.appLog)
                appWriter.reset();
            appStatus = prefs.appLog ? T("Waiting for an adapter", "Ожидание адаптера") : T("Off", "Выключено");
            return;
        }
        auto batch = collector.drain();
#ifdef QUOTA_GUI_UPGRADE_TEST
        batch.running = true;
#endif
        appRunning = batch.running;
        if (batch.unexpectedExit)
            ++batch.lostBuffers;
        if (collectorRecovery.observe(nowMs, batch, elevatedCollector))
            record(0, T("Collector restarted", "Сборщик перезапущен"));
        if (collectorRecovery.due && appError != batch.error)
            debugLog->add("collector retry in ms=" + std::to_string(collectorRecovery.due - nowMs));
        if (batch.error && batch.error != ERROR_CANCELLED && batch.error != appError) {
            record(2, T("Application monitoring: ", "Мониторинг приложений: ") + winError(batch.error));
            if ((batch.error == ERROR_ACCESS_DENIED || batch.error == ERROR_PRIVILEGE_NOT_HELD) && prefs.notify &&
                tray)
                tray->ShowBalloon("Quota Desktop",
                                  T("Data Usage → Monitoring: allow the collector to run as administrator.",
                                    "Расход → Мониторинг. Разрешите запуск сборщика от администратора."));
        }
        appError = batch.error;
        appStatus = appError == ERROR_CANCELLED ? T("Elevation cancelled. Collection stopped.",
                                                    "Повышение прав отменено. Сбор остановлен.")
                    : appError                  ? winError(appError)
                    : batch.waiting             ? T("Waiting for an adapter", "Ожидание адаптера")
                    : appRunning                ? T("Running", "Идёт сбор")
                                                : T("Starting…", "Запуск…");
        if (appRunning && !appError)
            appStatus += scheduledCollector ? T(" • Task Scheduler", " • Планировщик заданий")
                         : elevatedCollector ? T(" • Built-in (run as administrator)", " • Встроенный (от администратора)")
                                             : T(" • Built-in", " • Встроенный");
        if (appRunning) {
            const auto missing =
                appDns.poll(appFilters, target, own() && state.connected ? appAccount.key : std::string{});
            if (missing)
                appStatus +=
                    T(" • DNS names awaiting resolution ", " • Имена без IP-адреса ") + std::to_string(missing);
        }
        // A final batch can contain flows captured just before the adapter went down.
        if (startupApps.waiting() &&
            (Clock::now() >= startupDeadline || !startupApps.valid(utc, monitoredNetwork(target))))
            finishStartupApps();
        startupApps.drain(appMinutes, std::move(batch), appFilters, utc, appTimeline, appNetworks, appSubnets);
        if (!appRunning) {
            appDns.reset();
            for (auto& rule : appFilters)
                rule.resolved.clear();
        }
        flushApps((utc - 3) / 60 * 60);
    } catch (...) {
        trafficError();
    }
}
void Frame::monitorTick() {
    if (demo || closing || monitorBusy)
        return;
    monitorBusy = true;
    try {
        meterCheck();
        if (Clock::now() >= nextApps) {
            nextApps = Clock::now() + 1s;
            if (prefs.appLog || !appAdapter.empty() || appWriter)
                monitorApps();
        }
    } catch (...) {
        trafficError();
    }
    monitorBusy = false;
}

namespace {
bool needsElevation(DWORD error) {
    return error == ERROR_ACCESS_DENIED || error == ERROR_PRIVILEGE_NOT_HELD || error == ERROR_ELEVATION_REQUIRED;
}
#ifndef QUOTA_GUI_UPGRADE_TEST
// Wait for a real collector response, without blocking session renewal or saving draft settings.
AppBatch waitForCollector(wxWindow* parent, AppCollector& collector, const wxString& title) {
    auto batch = collector.drain();
    if (batch.error || batch.running || batch.waiting || !batch.flows.empty())
        return batch;
    wxDialog wait(parent, wxID_ANY, "Quota Desktop", wxDefaultPosition, wxDefaultSize, wxDEFAULT_DIALOG_STYLE);
    auto body = new wxBoxSizer(wxVERTICAL);
    body->Add(new wxStaticText(&wait, wxID_ANY, title), 0, wxALL, 16);
    body->Add(wait.CreateButtonSizer(wxCANCEL), 0, wxALIGN_RIGHT | wxALL, 8);
    wait.SetSizerAndFit(body);
    wait.CentreOnParent();
    wxTimer timer(&wait);
    auto deadline = Clock::now() + 17s;
    wait.Bind(
        wxEVT_TIMER,
        [&](wxTimerEvent&) {
            batch = collector.drain();
            if (batch.error || batch.running || batch.waiting || !batch.flows.empty())
                wait.EndModal(wxID_OK);
            else if (Clock::now() >= deadline) {
                batch.error = ERROR_TIMEOUT;
                wait.EndModal(wxID_OK);
            }
        },
        timer.GetId());
    timer.Start(75);
    if (wait.ShowModal() != wxID_OK)
        batch.error = ERROR_CANCELLED;
    timer.Stop();
    return batch;
}
#endif
} // namespace
int Frame::collectorConsent(wxWindow* parent, TaskMode action, bool offerDirect) {
    wxString text, verb;
    switch (action) {
    case TaskMode::Install:
        verb = T("Install", "Установить");
        text = T(
            "Only per-application usage needs this collector. Installation may prompt for administrator rights.\n\n"
            "Install copies QuotaCollector.exe to Program Files and creates an on-demand task for your Windows "
            "account. "
            "It starts the collector with elevated rights while monitoring is on. Quota Desktop keeps its "
            "current permissions.\n\n"
            "Local history keeps app names, byte totals and the verified Dualog account name and ID for 31 days. "
            "Packet contents are never stored. "
            "You can disable or remove the task in General settings.",
            "Сборщик нужен для расхода по приложениям. При установке Windows может запросить права администратора.\n\n"
            "При установке QuotaCollector.exe будет скопирован в Program Files. В планировщике появится задание "
            "для вашей учётной записи Windows. Оно запускает сборщик с повышенными правами по запросу "
            "программы. Сама Quota Desktop продолжит работать с прежними правами.\n\n"
            "На ПК 31 день хранятся имена программ, объёмы трафика, имя и идентификатор подтверждённого аккаунта "
            "Dualog. Содержимое пакетов не записывается. "
            "Отключить или удалить задание можно в общих настройках.");
        if (offerDirect)
            text += T("\n\nWithout installation uses the built-in collector. If needed, you can approve a one-time elevated launch.",
                      "\n\n«Без установки» запускает встроенный сборщик. Если прав недостаточно, можно разрешить разовый запуск от администратора.");
        break;
    case TaskMode::Enable:
        verb = T("Enable", "Включить");
        text = T("Windows will ask for permission to re-enable the task. Quota Desktop can then start the "
                 "collector with elevated privileges while application monitoring is on.",
                 "Windows запросит разрешение включить задание. При мониторинге приложений Quota Desktop сможет "
                 "запускать сборщик с повышенными правами.");
        break;
    case TaskMode::Disable:
        verb = T("Disable", "Отключить");
        text = T("Windows will ask for permission to disable the task. The installed file and history will "
                 "remain. Collection may require manual elevation.",
                 "Windows запросит разрешение отключить задание. Файл сборщика и история останутся. Для сбора "
                 "может потребоваться ручное повышение прав.");
        break;
    case TaskMode::Remove:
        verb = T("Remove", "Удалить");
        text = T("Windows will ask for permission to delete the task and remove QuotaCollector.exe from Program "
                 "Files. History will be kept.",
                 "Windows запросит разрешение удалить задание и QuotaCollector.exe из Program Files. История "
                 "сохранится.");
        break;
    case TaskMode::Update:
        verb = T("Update", "Обновить");
        text = T("Windows will ask for permission to replace QuotaCollector.exe in Program Files with the version "
                 "included in Quota Desktop. The task and history will be kept. You can update later in General "
                 "settings.",
                 "Windows запросит разрешение заменить QuotaCollector.exe в Program Files версией из Quota "
                 "Desktop. Задание и история сохранятся. Обновить сборщик можно и позже в общих настройках.");
        break;
    }
    wxMessageDialog prompt(parent, text, T("Traffic collector", "Сборщик трафика"),
                           (offerDirect ? wxYES_NO : wxOK) | wxCANCEL | wxCANCEL_DEFAULT | wxICON_WARNING);
    if (offerDirect)
        prompt.SetYesNoCancelLabels(verb, T("Without installation", "Без установки"), T("Cancel", "Отмена"));
    else
        prompt.SetOKCancelLabels(verb, wxID_CANCEL);
    auto choice = prompt.ShowModal();
    return choice == wxID_YES ? wxID_OK : choice;
}
bool Frame::collectorResult(wxWindow* parent, DWORD error, bool updating) {
    if (updating) {
        if (!error)
            record(1, T("Traffic collector updated", "Сборщик трафика обновлён"));
        else if (error == ERROR_CANCELLED)
            record(0, T("Traffic collector update cancelled", "Обновление сборщика трафика отменено"));
        else
            record(3, T("Traffic collector update failed: ", "Ошибка обновления сборщика трафика: ") + winError(error));
    }
    if (!error)
        return true;
    auto message =
        error == ERROR_CANCELLED ? T("Permission request cancelled. Settings were not changed.",
                                     "Запрос прав отменён. Настройки не изменены.")
        : needsElevation(error)
            ? T("Windows denied access. Use the current Windows administrator account for installation.",
                "Windows отказала в доступе. Для установки нужна текущая учётная запись Windows с правами "
                "администратора.")
            : winError(error);
    wxMessageBox(message, T("Traffic collector", "Сборщик трафика"),
                 wxOK | (error == ERROR_CANCELLED ? wxICON_INFORMATION : wxICON_WARNING), parent);
    return false;
}
bool Frame::applyMonitoring(wxWindow* parent, const std::string& rules, bool enable, bool excludeLocal) {
    if (demo || closing || monitorBusy)
        return false;
    const bool activate = enable && !appsEnabled();
    const auto target = monitorAdapter();
    AppBatch initial;
    bool adopt = false, installed = false;
    monitorBusy = true;
    struct Guard {
        Frame& frame;
        bool pending = false;
        ~Guard() {
            if (pending)
                frame.collector.stop();
            frame.monitorBusy = false;
        }
    } guard{*this};
    bool elevated = false;
    if (activate) {
        TaskStatus task = TaskStatus::Missing;
#ifdef QUOTA_GUI_UPGRADE_TEST
        task = testTask;
        const DWORD statusError = ERROR_SUCCESS;
        auto attempt = [&](bool admin) {
            ++testAttempts;
            AppBatch batch;
            batch.error = admin ? testAdminError : testDirectError;
            batch.running = !batch.error;
            return batch;
        };
        auto install = [&] {
            if (!testInstallSuccess)
                return DWORD(ERROR_CANCELLED);
            testTask = TaskStatus::Enabled;
            return DWORD(ERROR_SUCCESS);
        };
#else
        const auto statusError = collectorTaskStatus(task);
        auto attempt = [&](bool admin) {
            collector.start(target, admin);
            return waitForCollector(
                parent, collector,
                admin ? T("Starting collector…", "Запуск сборщика…")
                      : T("Checking collection permissions…", "Проверка доступа к сбору трафика…"));
        };
        auto install = [&] { return changeCollectorTask(TaskMode::Install, parent->GetHandle()); };
#endif
        // Offer installation before probing ETW, even with a full token or no adapter yet.
        if (!statusError && allowCollectorAction(TaskMode::Install, task, activate, false)) {
            const int choice = collectorConsent(parent, TaskMode::Install, true);
            if (choice == wxID_OK) {
                if (!collectorResult(parent, install()))
                    return false;
                installed = true;
            } else if (choice != wxID_NO)
                return false;
        }
        if (!installed && !target.empty() && (statusError || task != TaskStatus::Enabled)) {
            monitorApps(true);
            appNetworks = {};
            appSubnets = {};
            observeAppNetwork(std::time(nullptr), target, excludeLocal);
            appTimeline = {};
            appTimeline.select(std::time(nullptr), own() && state.connected ? appAccount : AppAccount{});
            guard.pending = true;
            initial = attempt(false);
            if (needsElevation(initial.error)) {
                collector.stop();
                wxMessageDialog confirm(parent,
                    T("The collector needs administrator rights. Run it once as administrator without installing it?",
                      "Сборщику нужны права администратора. Запустить его разово от администратора без установки?"),
                    T("Traffic collector", "Сборщик трафика"), wxYES_NO | wxNO_DEFAULT | wxICON_WARNING);
                if (confirm.ShowModal() != wxID_YES)
                    return false;
                elevated = true;
                initial = attempt(true);
            }
            if (!collectorResult(parent, initial.error))
                return false;
            adopt = true;
        }
    }
    auto saveFailure = [&] {
        wxMessageBox(installed ? T("The task is installed, but monitoring could not be saved. Remove the task in "
                                   "General settings or try enabling monitoring again.",
                                   "Задание установлено, но сохранить настройки мониторинга не удалось. Удалите "
                                   "задание в общих настройках или повторите включение мониторинга.")
                               : T("Could not save settings", "Не удалось сохранить настройки"),
                     "Quota Desktop", wxOK | wxICON_WARNING, parent);
    };
    if (closing) {
        if (installed)
            saveFailure();
        return false;
    }
    auto next = prefs;
    next.appRules = rules;
    next.excludeLocalServiceTraffic = excludeLocal;
    next.appLog = enable;
    next.trafficLog |= enable;
    try {
        saveSettings(next, configPath());
    } catch (...) {
        saveFailure();
        return false;
    }
    prefs = std::move(next);
    if (adopt) {
        appAdapter = target;
        appError = 0;
        scheduledCollector = false;
        elevatedCollector = elevated;
        debugLog->add(elevated ? "collector launch=admin" : "collector launch=user");
        cachedRules = rules;
        appFilters = monitoringExclusions(rules, excludeLocal);
        cachedLocalServiceTraffic = excludeLocal;
        guard.pending = false;
        const auto now = std::time(nullptr);
        observeAppNetwork(now, target, excludeLocal);
        appDns.poll(appFilters, target, own() && state.connected ? appAccount.key : std::string{});
        accumulateApps(appMinutes, std::move(initial), appFilters, now, appTimeline, appNetworks, appSubnets);
    } else if (appError)
        monitorApps(true);
    monitorApps();
    trafficUpdate();
    return true;
}
void Frame::offerCollectorUpdate() {
    if (demo || closing || monitorBusy || !appsEnabled())
        return;
    TaskStatus status{};
    bool changed = false;
    if (auto error = collectorTaskStatus(status, &changed)) {
        record(2, T("Cannot check traffic collector version: ", "Не удалось проверить версию сборщика трафика: ") + winError(error));
        return;
    }
    if (status == TaskStatus::Enabled && !changed)
        record(0, T("Traffic collector is up to date", "Сборщик трафика уже актуален"));
    if (status != TaskStatus::Enabled || !allowCollectorAction(TaskMode::Update, status, appsEnabled(), changed))
        return;
    monitorBusy = true;
    if (collectorConsent(this, TaskMode::Update) == wxID_OK) {
        if (scheduledCollector)
            monitorApps(true);
        collectorResult(this, changeCollectorTask(TaskMode::Update, GetHandle()), true);
    } else
        record(0, T("Traffic collector update declined", "Пользователь отказался обновлять сборщик трафика"));
    monitorBusy = false;
    nextApps = {};
}
void Frame::collectorSettings(wxWindow* parent) {
    if (demo || closing || monitorBusy)
        return;
    wxDialog dlg(parent, wxID_ANY, T("Collector • Task Scheduler", "Сборщик • Планировщик заданий"));
    auto rootSizer = new wxBoxSizer(wxVERTICAL);
    auto body = new wxBoxSizer(wxVERTICAL);
    rootSizer->Add(body, 1, wxALL | wxEXPAND, FromDIP(14));
    auto notice = new wxStaticText(
        &dlg, wxID_ANY,
        T("This optional task runs the traffic collector with elevated privileges only while application "
          "monitoring "
          "is active. The collector is installed in Program Files for the current user. Quota Desktop itself runs "
          "normally.",
          "Задание запускает сборщик с повышенными правами только при включённом мониторинге приложений. "
          "Сборщик устанавливается в Program Files для текущего пользователя. Quota Desktop работает с обычными "
          "правами."));
    notice->Wrap(FromDIP(425));
    body->Add(notice, 0, wxBOTTOM, 10);
    auto taskLabel = label(&dlg, row(body), " ", true, 1);
    auto buttons = row(body);
    auto hint = new wxStaticText(
        &dlg, wxID_ANY,
        T("Windows may ask for confirmation to change the task. Confirm using the same Windows administrator "
          "account. "
          "Changes take effect immediately. Disabling the task returns to manual elevation.",
          "Windows может запросить подтверждение при изменении задания. Нужна текущая учётная запись Windows "
          "с правами администратора. Изменения применяются сразу. При отключении задания повышение прав снова "
          "выполняется вручную."));
    if (!appsEnabled())
        hint->SetLabel(T("To install, enable or update the collector, turn on Data Usage → Monitoring → "
                         "Applications first. You can still disable or remove an existing task.",
                         "Для установки, включения или обновления сборщика сначала включите «Расход → Мониторинг "
                         "→ Приложения». Установленное задание можно отключить или удалить."));
    hint->Wrap(FromDIP(425));
    body->Add(hint, 0, wxTOP | wxBOTTOM, 10);
    body->Add(dlg.CreateButtonSizer(wxCLOSE), 0, wxALIGN_RIGHT);
    TaskStatus status = TaskStatus::Missing;
    bool changed = false;
    std::function<void()> refreshTask;
    auto applyTask = [&](TaskMode action) {
        if (monitorBusy || closing)
            return;
        if (!allowCollectorAction(action, status, appsEnabled(), changed))
            return;
        monitorBusy = true;
        if (collectorConsent(&dlg, action) != wxID_OK) {
            if (action == TaskMode::Update)
                record(0, T("Traffic collector update declined", "Пользователь отказался обновлять сборщик трафика"));
            monitorBusy = false;
            return;
        }
        const bool release = scheduledCollector && (action == TaskMode::Remove || action == TaskMode::Update);
        if (release)
            monitorApps(true);
        const auto result = changeCollectorTask(action, dlg.GetHandle());
        if (!result && !release &&
            (scheduledCollector || action == TaskMode::Install || action == TaskMode::Enable))
            monitorApps(true);
        monitorBusy = false;
        if ((!result || release) && !closing && prefs.appLog)
            monitorApps();
        refreshTask();
        collectorResult(&dlg, result, action == TaskMode::Update);
    };
    auto installTask = button(&dlg, buttons, T("Install", "Установить"), [&] { applyTask(TaskMode::Install); }, 1);
    auto toggle = button(
        &dlg, buttons, T("Disable", "Отключить"),
        [&] { applyTask(status == TaskStatus::Enabled ? TaskMode::Disable : TaskMode::Enable); }, 1);
    auto removeTask = button(&dlg, buttons, T("Remove", "Удалить"), [&] { applyTask(TaskMode::Remove); }, 1);
    auto updateTask = button(&dlg, buttons, T("Update", "Обновить"), [&] { applyTask(TaskMode::Update); }, 1);
    refreshTask = [&] {
        auto error = collectorTaskStatus(status, &changed);
        auto allowed = [&](TaskMode mode) {
            return !error && allowCollectorAction(mode, status, appsEnabled(), changed);
        };
        updateTask->Enable(allowed(TaskMode::Update));
        taskLabel->SetLabel(
            error                            ? winError(error)
            : status == TaskStatus::Enabled  ? T("Task enabled", "Задание включено")
            : status == TaskStatus::Disabled ? T("Task disabled", "Задание отключено")
            : status == TaskStatus::Incomplete
                ? T("Incomplete setup. Remove and reinstall.", "Неполная установка. Удалите и установите заново.")
                : T("Task not installed", "Задание не установлено"));
        if (changed)
            taskLabel->SetLabel(taskLabel->GetLabel() + T(" • Update available", " • Доступно обновление"));
        taskLabel->SetToolTip(taskLabel->GetLabel());
        installTask->Enable(allowed(TaskMode::Install));
        toggle->Enable(allowed(TaskMode::Enable) || allowed(TaskMode::Disable));
        toggle->SetLabel(status == TaskStatus::Disabled ? T("Enable", "Включить") : T("Disable", "Отключить"));
        removeTask->Enable(allowed(TaskMode::Remove));
        dlg.Layout();
    };
    dlg.SetSizerAndFit(rootSizer);
    dlg.CentreOnParent();
    refreshTask();
    dlg.ShowModal();
}
void Frame::monitorDialog() {
    wxDialog dlg(this, wxID_ANY, T("Monitoring", "Мониторинг"), wxDefaultPosition, wxDefaultSize,
                 wxDEFAULT_DIALOG_STYLE | wxRESIZE_BORDER);
    auto outer = new wxBoxSizer(wxVERTICAL);
    dlg.SetSizer(outer);
    auto tabs = new wxNotebook(&dlg, wxID_ANY);
    outer->Add(tabs, 1, wxALL | wxEXPAND, 8);
    auto page = [&](wxString title) {
        auto panel = new wxScrolledWindow(tabs, wxID_ANY, wxDefaultPosition, wxDefaultSize, wxVSCROLL);
        panel->SetScrollRate(0, FromDIP(12));
        tabs->AddPage(panel, title);
        auto s = new wxBoxSizer(wxVERTICAL);
        auto body = new wxBoxSizer(wxVERTICAL);
        s->Add(body, 1, wxALL | wxEXPAND, FromDIP(10));
        panel->SetSizer(s);
        return std::make_pair(panel, body);
    };
    auto note = [&](wxWindow* p, wxSizer* body, wxString text) {
        auto line = new wxStaticText(p, wxID_ANY, text);
        line->Wrap(FromDIP(535));
        body->Add(line, 0, wxTOP | wxBOTTOM, 6);
    };
    auto [usagePage, usageBox] = page(T("This PC", "Этот ПК"));
    auto controls = row(usageBox);
    auto rangeMode = new wxChoice(usagePage, wxID_ANY);
    rangeMode->Append(T("Hourly", "По часам"));
    rangeMode->Append(T("Daily", "По дням"));
    rangeMode->SetSelection(0);
    controls->Add(rangeMode, 0, wxRIGHT, 6);
    const Id today = std::time(nullptr) / 86400 * 86400;
    auto dateChoice = [&](int initial) {
        auto choice = new wxChoice(usagePage, wxID_ANY);
        for (int i = 0; i <= 30; ++i)
            choice->Append(W(utcTime(today - i * 86400).substr(0, 10)));
        choice->SetSelection(initial);
        controls->Add(choice, 0, wxRIGHT, 6);
        return choice;
    };
    auto date = dateChoice(0);
    auto hourChoice = [&](int offset) {
        auto choice = new wxChoice(usagePage, wxID_ANY);
        for (int i = 0; i < 24; ++i)
            choice->Append(wxString::Format("%02d:00", i + offset));
        choice->SetSelection(offset ? 23 : 0);
        controls->Add(choice, 0, wxRIGHT, 6);
        return choice;
    };
    auto fromHour = hourChoice(0);
    auto fromDay = dateChoice(6);
    label(usagePage, controls, W("–"));
    auto toHour = hourChoice(1);
    auto toDay = dateChoice(0);
    label(usagePage, controls, "UTC");
    auto layoutRange = [&] {
        const bool daily = rangeMode->GetSelection() == 1;
        for (auto control : {date, fromHour, toHour})
            control->Show(!daily);
        for (auto control : {fromDay, toDay})
            control->Show(daily);
        usagePage->Layout();
        usagePage->FitInside();
    };
    int detailHour = -1;
    auto appRefresh = new wxButton(usagePage, wxID_REFRESH, T("Refresh", "Обновить"));
    controls->Add(appRefresh);
    auto accountRow = row(usageBox);
    label(usagePage, accountRow, T("Account", "Аккаунт"), false, 0);
    auto accounts = new wxChoice(usagePage, wxID_ANY);
    accounts->SetMinSize(FromDIP(wxSize(180, -1)));
    accountRow->Add(accounts, 1, wxLEFT, 6);
    const AppAccount demoAccount{profile().verifiedAccountKey, profile().username};
    AppAccount activeAccount = demo ? demoAccount : appAccount;
    std::optional<std::string> accountFilter;
    if (!activeAccount.key.empty())
        accountFilter = activeAccount.key;
    std::vector<std::string> keys;
    auto graph = new wxPanel(usagePage, wxID_ANY, wxDefaultPosition, wxDefaultSize, wxFULL_REPAINT_ON_RESIZE);
    graph->SetMinSize(FromDIP(wxSize(450, 126)));
    graph->SetBackgroundStyle(wxBG_STYLE_PAINT);
    usageBox->Add(graph, 0, wxEXPAND | wxTOP, 5);
    auto appTotals = label(usagePage, row(usageBox), " ", true, 1);
    auto list =
        new wxListCtrl(usagePage, wxID_ANY, wxDefaultPosition, wxDefaultSize, wxLC_REPORT | wxLC_SINGLE_SEL);
    int col = 0;
    for (auto title : {T("Application", "Приложение"), T("In", "Вход."), T("Out", "Исход."),
                       T("Excluded", "Искл."), T("Counted", "Учтено"), T("Peak/min", "Пик/мин"), W("UTC")}) {
        list->InsertColumn(col, title, col ? wxLIST_FORMAT_RIGHT : wxLIST_FORMAT_LEFT,
                           FromDIP(col == 0   ? 148
                                   : col == 6 ? 64
                                              : 78));
        ++col;
    }
    list->SetMinSize(FromDIP(wxSize(360, 130)));
    usageBox->Add(list, 1, wxEXPAND | wxTOP, 4);
    auto appDetail = label(usagePage, row(usageBox), " ", false, 1);
    note(usagePage, usageBox,
         T("UTC. Click a day to see its hours. Click an hour again to reset. Dedicated svchost.exe services "
           "appear separately. Dualog includes all devices on the account.",
           "Время UTC. Нажмите на день для просмотра по часам. Повторный щелчок по часу снимает выбор. "
           "Службы с отдельным процессом svchost.exe показаны по именам. Dualog учитывает все устройства."));
    AppReport summary;
    AppImages images;
    std::future<std::pair<AppReport, AppImages>> reading;
    std::stop_source cancelRead;
    bool readPending = false;
    wxTimer reportTimer(&dlg);
    std::map<std::string, std::string> accountNames, networkNames;
    for (const auto& p : prefs.profiles) {
        if (p.verifiedAccountKey.size() == 64 && !p.username.empty())
            accountNames[p.verifiedAccountKey] = p.username;
        // The saved binding is adapter|server address|Windows network GUID|SSID.
        auto separator = p.network.find('|');
        if (separator != std::string::npos)
            separator = p.network.find('|', separator + 1);
        if (separator != std::string::npos && p.network.find('|', separator + 1) == separator + 39) {
            auto id = p.network.substr(separator + 1, 38);
            networkNames[id] = p.ssid.empty() ? p.name : p.ssid;
        }
    }
    auto updateChoices = [&] {
        if (!appAccount.key.empty())
            accountNames[appAccount.key] = appAccount.label;
        const auto current = monitoredNetwork(monitorAdapter());
        if (!current.empty())
            networkNames.try_emplace(current, S(T("Network", "Сеть")) + " (" + current.substr(1, 8) + ")");
    };
    updateChoices();
    std::map<std::string, wxString> serviceLabels;
    auto applicationLabel = [&](const std::string& name) {
        if (name.empty())
            return T("Unknown", "Неизвестно");
        if (name == "svchost.exe")
            return T("svchost.exe (unattributed)", "svchost.exe (без разбивки)");
        if (!name.starts_with("svchost.exe:"))
            return W(name);
        auto [it, inserted] = serviceLabels.try_emplace(name);
        if (inserted) {
            const auto service = W(name.substr(sizeof("svchost.exe")));
            it->second = service + " (svchost.exe)";
            if (auto manager = OpenSCManagerW(nullptr, nullptr, SC_MANAGER_CONNECT)) {
                wchar_t text[512]{};
                DWORD count = DWORD(std::size(text));
                const auto ok = GetServiceDisplayNameW(manager, service.wc_str(), text, &count);
                CloseServiceHandle(manager);
                if (ok && *text && service != text)
                    it->second = service + W(" — ") + text;
            }
        }
        return it->second;
    };
    struct ImageRow {
        wxString tip;
        std::vector<std::wstring> paths;
    };
    std::vector<ImageRow> imageRows;
    long hovered = -1;
    auto resetTip = [&] {
        hovered = -1;
        list->UnsetToolTip();
    };
    auto clearRows = [&] {
        resetTip();
        imageRows.clear();
        list->DeleteAllItems();
    };
    auto describeRow = [&](const std::string& name) {
        auto label = applicationLabel(name);
        auto& row = imageRows.emplace_back();
        const bool service = name.starts_with("svchost.exe:");
        const auto exe = service ? std::string("svchost.exe") : name;
        row.tip = service ? label + "\n" + W(exe) : W(exe);
        auto found = images.find(exe);
        if (found != images.end()) {
            for (const auto& image : found->second) {
                if (service) {
                    wchar_t dir[MAX_PATH]{};
                    const auto n = GetSystemDirectoryW(dir, MAX_PATH);
                    if (!n || n >= MAX_PATH ||
                        _wcsicmp(image.path.c_str(), (std::wstring(dir) + L"\\svchost.exe").c_str()))
                        continue;
                }
                if (row.paths.empty())
                    row.tip += "\n" + T("Running processes at refresh", "Запущенные процессы на момент обновления");
                row.paths.push_back(image.path);
                row.tip += "\n" + wxString(image.path);
                if (!image.title.empty()) {
                    row.tip += "\n" + wxString(image.title);
                    if (found->second.size() == 1 && exe != "svchost.exe")
                        label = wxString(image.title);
                }
                if (!image.company.empty())
                    row.tip += "\n" + wxString(image.company);
                if (!image.version.empty())
                    row.tip += "\n" + T("Version ", "Версия ") + wxString(image.version);
            }
        }
        if (row.paths.empty() && !name.empty())
            row.tip += "\n" + T("No accessible running image", "Путь к запущенному процессу недоступен");
        return label;
    };
    list->Bind(wxEVT_MOTION, [&](wxMouseEvent& event) {
        int flags{};
        const auto index = list->HitTest(event.GetPosition(), flags);
        if (index != hovered) {
            resetTip();
            if (index >= 0 && size_t(index) < imageRows.size()) {
                hovered = index;
                if (!imageRows[index].tip.empty())
                    list->SetToolTip(imageRows[index].tip);
            }
        }
        event.Skip();
    });
    list->Bind(wxEVT_LEAVE_WINDOW, [&](wxMouseEvent& event) { resetTip(); event.Skip(); });
    list->Bind(wxEVT_MOUSEWHEEL, [&](wxMouseEvent& event) { resetTip(); event.Skip(); });
    list->Bind(wxEVT_CONTEXT_MENU, [&](wxContextMenuEvent& event) {
        int flags{};
        const auto point = event.GetPosition();
        const auto index = point == wxDefaultPosition
            ? list->GetNextItem(-1, wxLIST_NEXT_ALL, wxLIST_STATE_SELECTED)
            : list->HitTest(list->ScreenToClient(point), flags);
        if (index < 0 || size_t(index) >= imageRows.size())
            return;
        resetTip();
        const auto item = imageRows[index];
        list->SetItemState(index, wxLIST_STATE_SELECTED, wxLIST_STATE_SELECTED);
        wxMenu menu;
        auto open = menu.Append(wxID_ANY, T("Open file location", "Открыть расположение файла"));
        open->Enable(!item.paths.empty());
        auto copy = menu.Append(wxID_ANY, T("Copy details", "Копировать сведения"));
        copy->Enable(!item.tip.empty());
        const int choice = list->GetPopupMenuSelectionFromUser(menu);
        if (choice == copy->GetId() && wxTheClipboard->Open()) {
            wxTheClipboard->SetData(new wxTextDataObject(item.tip));
            wxTheClipboard->Close();
        }
        if (choice != open->GetId() || item.paths.empty())
            return;
        size_t selected = 0;
        if (item.paths.size() > 1) {
            wxArrayString paths;
            for (const auto& path : item.paths)
                paths.Add(wxString(path));
            wxSingleChoiceDialog pick(&dlg, T("Choose a running executable", "Выберите запущенный файл"),
                                      open->GetItemLabelText(), paths);
            if (pick.ShowModal() != wxID_OK || pick.GetSelection() < 0)
                return;
            selected = size_t(pick.GetSelection());
        }
        if (!revealImage(item.paths[selected]))
            wxMessageBox(T("Cannot locate the file. Refresh the report.",
                           "Не удалось найти файл. Обновите отчёт."), dlg.GetTitle(), wxOK | wxICON_WARNING, &dlg);
    });
    auto renderReport = [&] {
        if (!activeAccount.key.empty())
            summary.accounts[activeAccount.key] = activeAccount.label;
        if (accountFilter)
            summary.accounts.try_emplace(*accountFilter, S(accounts->GetStringSelection()));
        for (const auto& [key, name] : summary.accounts)
            if (key.size() == 64 && !name.empty())
                accountNames[key] = name;
        accounts->Freeze();
        accounts->Clear();
        accounts->Append(T("All accounts on this PC", "Все аккаунты этого ПК"));
        keys.clear();
        int selected = 0;
        for (const auto& [key, name] : summary.accounts) {
            auto text = key.empty() ? T("Unassigned / older records", "Без привязки и старые записи") : W(name);
            if (!key.empty() && std::count_if(summary.accounts.begin(), summary.accounts.end(),
                                              [&](const auto& item) { return item.second == name; }) > 1)
                text += " (" + W(key.substr(0, 8)) + ")";
            keys.push_back(key);
            accounts->Append(text);
            if (accountFilter && *accountFilter == key)
                selected = int(keys.size());
        }
        accounts->SetSelection(selected);
        accounts->Thaw();
        graph->Refresh();
        list->Freeze();
        clearRows();
        std::vector<std::pair<std::string, AppBytes>> items(summary.totals.begin(), summary.totals.end());
        std::sort(items.begin(), items.end(),
                  [](const auto& a, const auto& b) { return a.second.counted() > b.second.counted(); });
        if (summary.hotspot)
            items.insert(items.begin(), {hotspotKey, *summary.hotspot});
        for (const auto& [name, a] : items) {
            wxString label;
            if (name == hotspotKey) {
                label = T("Mobile hotspot ≈", "Мобильный хотспот ≈");
                imageRows.emplace_back().tip = T(
                    "Client IPv4 traffic. Excluded includes local traffic. External traffic is estimated by route. "
                    "Counted once in the total and chart. Adapter traffic already includes it.",
                    "IPv4 клиентов. В «Искл.» входит локальный обмен. Внешний трафик оценён по маршруту. "
                    "Включён один раз в сумму и график. Счётчик адаптера уже учитывает этот трафик.");
            } else {
                label = describeRow(name);
            }
            auto index = list->InsertItem(list->GetItemCount(), label);
            list->SetItem(index, 1, mbText(a.rx));
            list->SetItem(index, 2, mbText(a.tx));
            list->SetItem(index, 3, mbText(a.excluded));
            list->SetItem(index, 4, mbText(a.counted()));
            list->SetItem(index, 5, mbText(a.peak));
            auto peak = utcTime(a.peakUtc);
            list->SetItem(index, 6,
                          a.peak ? W((summary.range.days ? peak.substr(5, 5) + " " : "") + peak.substr(11, 5))
                                 : W("—"));
        }
        list->SetColumnWidth(6, FromDIP(summary.range.days ? 108 : 64));
        list->SetColumnWidth(0, FromDIP(images.empty() && serviceLabels.empty() && !summary.hotspot ? 148 : 260));
        list->Thaw();
        auto number = [](bool known, double amount) { return known ? wxString::Format("%.2f", amount) : W("—"); };
        const auto h = summary.range.selected < 0 ? -1 : summary.range.selected - summary.range.first;
        const bool known = h < 0 ? std::any_of(
                                       summary.known.begin(), summary.known.end(), [](bool v) { return v; })
                                 : summary.known[h];
        appTotals->SetLabel(T("Apps + hotspot  ", "Приложения + хотспот  ") +
                            (known ? mbText(summary.countedBytes()) : W("—")) +
                            T("    Adapter  ", "    Адаптер  ") + number(summary.adapterKnown, summary.adapterMB) +
                            "    Dualog  " + number(summary.quotaKnown, summary.quotaMB) + " MB");
        appDetail->SetLabel(summary.incomplete ? T("Incomplete data. Some events could not be read.",
                                                   "Данные неполные. Часть событий пропущена.")
                            : !known           ? T("No samples. Enable monitoring on the Applications tab.",
                                                   "Нет замеров. Включите мониторинг на вкладке «Приложения».")
                            : h >= 0 ? wxString::Format("%02d:00 – %02d:00 UTC", detailHour, detailHour + 1)
                                     : T("Completed minutes only.", "Только завершённые минуты."));
    };
    auto startRead = [&] {
        readPending = false;
        cancelRead = {};
        AppRange range;
        if (rangeMode->GetSelection() == 1) {
            range.day = today - fromDay->GetSelection() * 86400;
            range.days = fromDay->GetSelection() - toDay->GetSelection() + 1;
        } else {
            range.day = today - date->GetSelection() * 86400;
            range.first = fromHour->GetSelection();
            range.end = toHour->GetSelection() + 1;
            range.selected = detailHour;
        }
        try {
            if (!demo) {
                reading = std::async(std::launch::async, [dir = trafficLogDirectory(), range, accountFilter,
                                                           stop = cancelRead.get_token()] {
                    auto report = readApps(dir, range, accountFilter, stop);
                    AppImages details;
                    try {
                        details = runningImages(report, stop);
                    } catch (...) {
                        // Optional file metadata must not hide a valid traffic report.
                    }
                    return std::make_pair(std::move(report), std::move(details));
                });
                reportTimer.Start(50);
                return;
            }
            summary.range = range;
            // Offline demo uses only synthetic data and never reads the user's traffic history.
            constexpr int mb[] = {2, 1,  3,  1,  2,  4,  12, 29, 18, 42, 15, 9,
                                  8, 32, 47, 18, 13, 25, 34, 8,  11, 6,  5,  2};
            const int hours = range.days ? range.days * 24 : range.count();
            for (int i = 0; i < hours; ++i) {
                const int hour = range.days ? i % 24 : range.first + i;
                const int bar = range.days ? i / 24 : i;
                const auto stamp = range.day + (range.days ? i : hour) * 3600;
                const auto amount = uint64_t(mb[hour]) * (1 + (stamp / 86400 + 2) % 3);
                summary.bars[bar] += amount * 1000000;
                summary.known[bar] = true;
                if (range.selected >= 0 && hour != range.selected)
                    continue;
                int index = 0;
                for (const auto* name :
                     {"browser.exe", "mail.exe", "teams.exe", "sync.exe", "quota desktop.exe"}) {
                    const int share[] = {42, 24, 18, 12, 4};
                    auto& bytes = summary.totals[name];
                    auto counted = amount * 10000 * share[index++];
                    auto excluded = index == 2 ? counted / 4 : 0;
                    bytes.rx += counted * 9 / 10 + excluded;
                    bytes.tx += counted / 10;
                    bytes.excluded += excluded;
                    if (counted / 5 > bytes.peak) {
                        bytes.peak = counted / 5;
                        bytes.peakUtc = stamp + index * 60;
                    }
                }
                summary.adapterMB += amount * 1.06;
                summary.quotaMB += amount * 1.12;
            }
            summary.adapterKnown = summary.quotaKnown = true;
        } catch (...) {
            summary.incomplete = true;
        }
        renderReport();
    };
    auto display = [&] {
        summary = {};
        images.clear();
        clearRows();
        appTotals->SetLabel(T("Loading…", "Загрузка…"));
        appDetail->SetLabel("");
        graph->Refresh(false);
        if (reading.valid()) {
            readPending = true;
            cancelRead.request_stop();
        } else
            startRead();
    };
    dlg.Bind(
        wxEVT_TIMER,
        [&](wxTimerEvent&) {
            if (!reading.valid() || reading.wait_for(0s) != std::future_status::ready)
                return;
            reportTimer.Stop();
            try {
                auto result = reading.get();
                if (!readPending) {
                    summary = std::move(result.first);
                    images = std::move(result.second);
                }
            } catch (...) {
                summary.incomplete = true;
            }
            if (readPending)
                startRead();
            else
                renderReport();
        },
        reportTimer.GetId());
    graph->Bind(wxEVT_PAINT, [&](wxPaintEvent&) {
        wxAutoBufferedPaintDC dc(graph);
        dc.SetBackground(wxBrush(graph->GetBackgroundColour()));
        dc.Clear();
        const auto size = graph->GetClientSize();
        const auto plot = usagePlot(dc, size, summary);
        if (reading.valid() || plot.width < plot.count || plot.bottom <= plot.top)
            return;
        const int height = plot.bottom - plot.top;
        dc.SetTextForeground(graph->GetForegroundColour());
        dc.SetPen(wxPen(wxSystemSettings::GetColour(wxSYS_COLOUR_3DSHADOW)));
        for (int i = 0; i <= plot.divisions; ++i) {
            const int y = plot.bottom - i * height / plot.divisions;
            const auto text = plot.tick(i);
            const auto extent = dc.GetTextExtent(text);
            dc.DrawText(text, plot.margin - extent.x - 6, y - extent.y / 2);
            dc.DrawText(text, plot.edge(plot.count) + 6, y - extent.y / 2);
            dc.DrawLine(plot.margin, y, plot.edge(plot.count), y);
        }
        dc.SetPen(*wxTRANSPARENT_PEN);
        const bool daily = summary.range.days != 0;
        const int spacing = dc.GetTextExtent("00:00").x + dc.GetCharWidth();
        const bool longLabel = plot.width >= plot.count * spacing;
        const int minimum = dc.GetTextExtent("00").x + dc.GetCharWidth();
        int stride = 1;
        for (int step : {1, 2, 3, 4, 6, 8, 12, 24, 31}) {
            stride = step;
            if (plot.width * step >= plot.count * minimum)
                break;
        }
        for (int i = 0; i < plot.count; ++i) {
            const int x = plot.edge(i), width = plot.edge(i + 1) - x;
            if (summary.known[i]) {
                const int bar =
                    std::max(2, int(height * (double(summary.bars[i]) / (plot.step * plot.divisions))));
                dc.SetBrush(wxBrush(summary.range.selected == summary.range.first + i ? wxColour(44, 112, 190)
                                                                                      : wxColour(0, 132, 109)));
                dc.DrawRectangle(x, plot.bottom - bar, std::max(1, width - 2), bar);
            }
            if (i % stride == 0) {
                auto text = wxString::Format(longLabel ? "%02d:00" : "%02d", summary.range.first + i);
                if (daily) {
                    const auto day = utcTime(summary.range.day + i * 86400);
                    text = W(day.substr(8, 2) + (longLabel ? "." + day.substr(5, 2) : ""));
                }
                dc.DrawText(text, x + (width - dc.GetTextExtent(text).x) / 2, plot.bottom + 3);
            }
        }
    });
    graph->Bind(wxEVT_LEFT_DOWN, [&](wxMouseEvent& e) {
        if (reading.valid())
            return;
        wxClientDC dc(graph);
        const int slot = usagePlot(dc, graph->GetClientSize(), summary).slotAt(e.GetX());
        if (slot < 0)
            return;
        if (summary.range.days) {
            date->SetSelection(int((today - summary.range.day) / 86400) - slot);
            fromHour->SetSelection(0);
            toHour->SetSelection(23);
            detailHour = -1;
            rangeMode->SetSelection(0);
            layoutRange();
        } else {
            const int hour = summary.range.first + slot;
            detailHour = detailHour == hour ? -1 : hour;
        }
        display();
    });
    accounts->Bind(wxEVT_CHOICE, [&](wxCommandEvent& event) {
        accountFilter.reset();
        if (event.GetSelection() > 0)
            accountFilter = keys.at(event.GetSelection() - 1);
        display();
    });
    for (auto control : {rangeMode, date, fromHour, toHour, fromDay, toDay})
        control->Bind(wxEVT_CHOICE, [&, control](wxCommandEvent&) {
            detailHour = -1;
            if (fromHour->GetSelection() > toHour->GetSelection())
                (control == fromHour ? toHour : fromHour)->SetSelection(control->GetSelection());
            if (fromDay->GetSelection() < toDay->GetSelection())
                (control == fromDay ? toDay : fromDay)->SetSelection(control->GetSelection());
            if (control == rangeMode)
                layoutRange();
            display();
        });
    appRefresh->Bind(wxEVT_BUTTON, [&](auto&) { display(); });
    auto [apps, box] = page(T("Applications", "Приложения"));
    auto enable = check(apps, row(box),
                        T("Monitor applications on the active profile’s adapter",
                          "Собирать расход приложений на адаптере активного профиля"),
                        prefs.appLog);
    auto status = label(apps, row(box), " ", true, 1);
    note(
        apps, box,
        T("Also enables the traffic log. Windows may request permission for the collector. Local history keeps "
          "app "
          "names, byte totals and the verified Dualog account name and ID for 31 days. No packet contents or "
          "destination addresses are stored.",
          "Также включает журнал трафика. Windows может запросить разрешение для сборщика. На ПК 31 день хранятся "
          "имена программ, объёмы трафика, имя и идентификатор подтверждённого аккаунта Dualog. Содержимое "
          "пакетов "
          "и адреса назначения не сохраняются."));
    auto excludeLocal = check(apps, row(box), T("Exclude local traffic", "Исключать локальный трафик"),
                              prefs.excludeLocalServiceTraffic);
    excludeLocal->SetToolTip(
        T("Excludes the monitored adapter’s current IPv4 and IPv6 subnets, all multicast "
          "(including video) and limited broadcast. Updates automatically when the network changes.",
          "Исключает текущие подсети IPv4 и IPv6 выбранного адаптера, весь multicast "
          "(включая видео) и ограниченное широковещание. Подсети обновляются автоматически."));
    auto exclusionRow = row(box);
    label(apps, exclusionRow,
          T("All accounts and networks • one rule per line",
            "Для всех аккаунтов и сетей • по одному правилу на строку"),
          true, 1);
    auto rules = new wxTextCtrl(apps, wxID_ANY, {}, wxDefaultPosition, FromDIP(wxSize(280, 65)), wxTE_MULTILINE);
    rules->SetMaxLength(8192);
    rules->SetToolTip("outlook.exe\nsync.exe@192.168.1.10\n*@dualog.pc");
    box->Add(rules, 1, wxEXPAND);
    auto scopedRow = row(box);
    label(apps, scopedRow, T("Restricted exclusions", "Исключения с условиями"), true, 1);
    auto scoped = new wxListCtrl(apps, wxID_ANY, wxDefaultPosition, FromDIP(wxSize(280, 84)),
                                 wxLC_REPORT | wxLC_SINGLE_SEL | wxLC_HRULES | wxLC_VRULES);
    scoped->InsertColumn(0, T("Rule", "Правило"));
    scoped->InsertColumn(1, T("Accounts", "Аккаунты"));
    scoped->InsertColumn(2, T("Network", "Сеть"));
    scoped->Bind(wxEVT_SIZE, [scoped](wxSizeEvent& event) {
        const int width = std::max(scoped->FromDIP(360), scoped->GetClientSize().x - 2);
        const int ruleWidth = width * 35 / 100;
        const int accountWidth = width * 38 / 100;
        scoped->SetColumnWidth(0, ruleWidth);
        scoped->SetColumnWidth(1, accountWidth);
        scoped->SetColumnWidth(2, width - ruleWidth - accountWidth);
        event.Skip();
    });
    auto selectedRule = [scoped] { return scoped->GetNextItem(-1, wxLIST_NEXT_ALL, wxLIST_STATE_SELECTED); };
    box->Add(scoped, 1, wxEXPAND);
    std::vector<wxString> restricted;
    auto combined = [&] {
        auto text = rules->GetValue();
        for (const auto& line : restricted) {
            if (!text.empty() && !text.EndsWith("\n"))
                text += "\n";
            text += line;
        }
        return text;
    };
    auto choices = [](auto names) {
        std::map<std::string, size_t> counts;
        for (const auto& item : names)
            ++counts[item.second];
        for (auto& [key, name] : names)
            if (counts.at(name) > 1)
                name += " (" + key.substr(key.starts_with("{") ? 1 : 0, 8) + ")";
        return names;
    };
    auto showRules = [&](const wxString& text) {
        const auto users = choices(accountNames);
        const auto nets = choices(networkNames);
        restricted.clear();
        scoped->DeleteAllItems();
        wxArrayString global;
        for (auto line : wxSplit(text, '\n', '\0')) {
            if (line.Contains("|")) {
                try {
                    const auto parsed = exclusions(S(line));
                    const auto& rule = parsed.at(0);
                    wxString names;
                    for (const auto& id : rule.accounts) {
                        if (!names.empty())
                            names += ", ";
                        names += W(users.contains(id) ? users.at(id) : id.substr(0, 8));
                    }
                    auto net = rule.network.empty()
                                   ? T("All networks", "Все сети")
                                   : W(nets.contains(rule.network) ? nets.at(rule.network) : rule.network);
                    const auto index = scoped->InsertItem(scoped->GetItemCount(), line.BeforeFirst('|'));
                    scoped->SetItem(index, 1, names.empty() ? T("All accounts", "Все аккаунты") : names);
                    scoped->SetItem(index, 2, net);
                    restricted.push_back(line);
                    continue;
                } catch (const std::invalid_argument&) {
                    // Keep invalid text editable so the user can correct it.
                }
            }
            global.Add(line);
        }
        rules->SetValue(wxJoin(global, '\n', '\0'));
    };
    showRules(W(prefs.appRules));
    auto savedRules = combined();
    auto addRule = new wxButton(apps, wxID_ANY, T("Add exclusion…", "Добавить исключение…"));
    exclusionRow->Add(addRule);
    auto addSelected = [&] {
        updateChoices();
        wxTextCtrl draft(apps, wxID_ANY, combined(), wxDefaultPosition, wxDefaultSize, wxTE_MULTILINE);
        draft.Hide();
        auto nets = choices(networkNames);
        const auto adapter = monitorAdapter();
        if (auto it = nets.find(monitoredNetwork(adapter)); it != nets.end())
            it->second += S(T(" (current)", " (текущая)"));
        addExclusion(&dlg, &draft, ru, adapter, choices(accountNames), nets);
        if (draft.GetValue() != combined())
            showRules(draft.GetValue());
    };
    auto removeRule = new wxButton(apps, wxID_ANY, T("Remove", "Удалить"));
    scopedRow->Add(removeRule);
    auto removeSelected = [&] {
        auto i = selectedRule();
        if (i != wxNOT_FOUND) {
            restricted.erase(restricted.begin() + i);
            scoped->DeleteItem(i);
        }
    };
    note(apps, box,
         T("Changes affect new samples only. Adapter and Dualog totals stay unchanged.",
           "Правила действуют на новые замеры. Счётчики адаптера и Dualog не меняются."));
    auto buttons = row(box);
    auto applyApps = [&] {
        if (combined().size() > 8192) {
            wxMessageBox(T("The list exceeds 8192 characters.", "Список превышает 8192 символа."), "Quota Desktop",
                         wxOK | wxICON_WARNING, &dlg);
            return;
        }
        auto text = S(combined());
        try {
            exclusions(text);
        } catch (const std::invalid_argument& e) {
            wxMessageBox(T("Invalid rule, line ", "Ошибка в правиле, строка ") + W(e.what()), "Quota Desktop",
                         wxOK | wxICON_WARNING, &dlg);
            return;
        }
        if (!applyMonitoring(&dlg, text, enable->GetValue(), excludeLocal->GetValue()))
            enable->SetValue(prefs.appLog);
        else
            savedRules = combined();
    };
    auto admin =
        button(apps, buttons, T("Run collector as administrator", "Запустить сборщик от администратора"), [&] {
            if (!demo && appsEnabled() && !monitorBusy &&
                (needsElevation(appError) || appError == ERROR_CANCELLED)) {
                monitorBusy = true;
                if (wxMessageBox(T("Run the collector as administrator until it stops? Windows will ask for "
                                   "permission. No task will be installed.",
                                   "Запустить сборщик с правами администратора до его остановки? Windows запросит "
                                   "разрешение. Задание не устанавливается."),
                                 "Quota Desktop", wxYES_NO | wxNO_DEFAULT | wxICON_WARNING, &dlg) == wxYES) {
                    monitorApps(false, true);
                    if (appError == ERROR_CANCELLED)
                        collectorResult(&dlg, appError);
                }
                monitorBusy = false;
            }
        });
    button(apps, buttons, T("Task Scheduler…", "Планировщик заданий…"), [&] {
        collectorSettings(&dlg);
    })->Enable(!demo);
    note(apps, box,
         T("An enabled task starts the collector with elevated rights when monitoring begins. Turning off "
           "traffic logging stops collection.",
           "При включённом задании сборщик запускается с повышенными правами. Отключение журнала "
           "трафика останавливает сбор."));
    auto [net, body] = page(T("Metered connection", "Лимитное подключение"));
    label(net, row(body), T("Profile  ", "Профиль  ") + W(profile().name), true, 1);
    auto current = label(net, row(body), " ", false, 1);
    auto original = label(net, row(body), " ", false, 1);
    auto appLast = label(net, row(body), " ", false, 1);
    auto active =
        check(net, row(body),
              T("Automatically restore Metered Connection", "Автоматически восстанавливать лимитное подключение"),
              profile().autoMeter);
    auto alerts =
        check(net, row(body), T("Notify when restored", "Уведомлять о восстановлении"), profile().meterNotify);
    note(net, body,
         T("Only for the Windows network shown above. The first setting is saved before any change. Checked after "
           "wake, reconnection and every 30 seconds. Turning this off keeps the current Windows setting.",
           "Только для указанной сети Windows. Исходный режим сохраняется до первого изменения. Проверка после "
           "сна, переподключения и каждые 30 секунд. При выключении текущий режим Windows сохраняется."));
    auto costName = [&](const MeteredState& v) {
        return isMetered(v) ? T("Metered", "Лимитное") : T("Unmetered", "Безлимитное");
    };
    MeteredState shown;
    auto query = [&] {
        shown = {};
        if (demo)
            return;
        auto adapter = monitorAdapter();
        // WinRT NetworkId and IP Helper NetworkGuid can differ on the same connection.
        // Exclusions use the latter, just like traffic samples and scoped DNS queries.
        const auto network = monitoredNetwork(adapter);
        auto err = adapter.empty() ? ERROR_NOT_CONNECTED : queryMetered(adapter, shown);
        if (!err && !network.empty() && !shown.profile.empty() && network == monitoredNetwork(adapter))
            networkNames[network] = shown.profile;
        meterStatus = err ? winError(err) : costName(shown);
    };
    query();
    auto netRow = row(body);
    auto applyCost = [&] {
        auto next = prefs;
        auto& f = next.current();
        f.autoMeter = active->GetValue();
        f.meterNotify = alerts->GetValue();
        if (f.autoMeter) {
            MeteredState live;
            auto err = queryMetered(monitorAdapter(), live);
            if (!err && !f.ssid.empty() &&
                wifiReconnectProfile(live.adapter, f.ssid) != W(live.profile).ToStdWstring())
                err = ERROR_NETWORK_UNREACHABLE;
            if (err || !sameMeteredNetwork(shown, live) ||
                (!f.meterOriginal.adapter.empty() && !sameMeteredNetwork(f.meterOriginal, live))) {
                wxMessageBox(err ? winError(err)
                                 : T("Network changed or does not match the saved network.",
                                     "Сеть изменилась или не совпадает с сохранённой."),
                             "Quota Desktop", wxOK, &dlg);
                query();
                return;
            }
            for (auto& other : next.profiles)
                if (&other != &f && sameMeteredNetwork(other.meterOriginal, live)) {
                    wxMessageBox(T("Network already saved in profile ", "Сеть уже сохранена в профиле ") +
                                     W(other.name),
                                 "Quota Desktop", wxOK, &dlg);
                    return;
                }
            if (f.meterOriginal.adapter.empty())
                f.meterOriginal = live;
        }
        try {
            saveSettings(next, configPath());
        } catch (...) {
            wxMessageBox(T("Cannot save original settings", "Не удалось сохранить исходный режим"),
                         "Quota Desktop", wxOK, &dlg);
            return;
        }
        prefs = std::move(next);
        nextMeter = {};
        meterError = 0;
        meterWaiting = false;
        meterMismatchUntil = {};
        query();
    };
    auto restoreCost = button(net, netRow, T("Restore original", "Вернуть исходный режим"), [&] {
        if (wxMessageBox(T("Stop automatic restoration and restore the original Windows setting?",
                           "Остановить контроль и вернуть исходный режим Windows?"),
                         "Quota Desktop", wxYES_NO | wxNO_DEFAULT | wxICON_QUESTION, &dlg) != wxYES)
            return;
        auto& p = profile();
        const bool wasEnabled = p.autoMeter;
        p.autoMeter = false;
        active->SetValue(false);
        try {
            saveSettings(prefs, configPath());
        } catch (...) {
            p.autoMeter = wasEnabled;
            active->SetValue(wasEnabled);
            wxMessageBox(T("Could not save settings", "Не удалось сохранить настройки"), "Quota Desktop", wxOK,
                         &dlg);
            return;
        }
        std::string trace;
        const auto err = setMetered(p.meterOriginal, false, &trace);
        debugLog->add("metered restore" + trace + " result=" + std::to_string(err));
        if (err) {
            wxMessageBox(winError(err), "Quota Desktop", wxOK, &dlg);
            return;
        }
        p.meterOriginal = {};
        p.meterRestored = 0;
        save();
        query();
    });
    button(net, netRow, T("Refresh", "Обновить"), [&] { query(); });
    auto monitorFooter = new wxBoxSizer(wxHORIZONTAL);
    outer->Add(monitorFooter, 0, wxEXPAND | wxLEFT | wxRIGHT | wxBOTTOM, 8);
    auto hint = label(&dlg, monitorFooter, " ", false, 1);
    auto apply = new wxButton(&dlg, wxID_APPLY, T("Apply", "Применить"));
    auto close = new wxButton(&dlg, wxID_CLOSE, T("Close", "Закрыть"));
    monitorFooter->Add(apply, 0, wxRIGHT, 6);
    monitorFooter->Add(close);
    dlg.SetEscapeId(wxID_CLOSE);
    const auto appTitle = tabs->GetPageText(1), costTitle = tabs->GetPageText(2);
    auto appsChanged = [&] {
        return enable->GetValue() != prefs.appLog || combined() != savedRules ||
               excludeLocal->GetValue() != prefs.excludeLocalServiceTraffic;
    };
    auto costChanged = [&] {
        return active->GetValue() != profile().autoMeter || alerts->GetValue() != profile().meterNotify;
    };
    auto retryApps = [&] { return appsEnabled() && appError != 0; };
    auto updateFooter = [&] {
        removeRule->Enable(selectedRule() != wxNOT_FOUND);
        const bool a = !demo && appsChanged(), c = !demo && costChanged();
        const int pageIndex = tabs->GetSelection();
        const bool changed = (pageIndex == 1 && a) || (pageIndex == 2 && c);
        apply->Enable(!demo && !monitorBusy && (changed || (pageIndex == 1 && retryApps())));
        auto title = [&](int i, const wxString& text, bool dirty) {
            const auto marked = dirty ? text + " *" : text;
            if (tabs->GetPageText(i) != marked)
                tabs->SetPageText(i, marked);
        };
        title(1, appTitle, a);
        title(2, costTitle, c);
        hint->SetLabel(changed  ? T("Apply saves this tab only", "Применить изменения на текущей вкладке")
                       : a || c ? T("Unsaved changes on another tab", "Есть изменения на другой вкладке")
                                : wxString{});
    };
    auto edited = [&](wxCommandEvent& event) {
        updateFooter();
        event.Skip();
    };
    for (auto field : {enable, excludeLocal, active, alerts})
        field->Bind(wxEVT_CHECKBOX, edited);
    addRule->Bind(wxEVT_BUTTON, [&](wxCommandEvent&) {
        addSelected();
        updateFooter();
    });
    removeRule->Bind(wxEVT_BUTTON, [&](wxCommandEvent&) {
        removeSelected();
        updateFooter();
    });
    rules->Bind(wxEVT_TEXT, edited);
    scoped->Bind(wxEVT_LIST_ITEM_SELECTED, edited);
    scoped->Bind(wxEVT_LIST_ITEM_DESELECTED, edited);
    apply->Bind(wxEVT_BUTTON, [&](wxCommandEvent&) {
        if (!demo && !monitorBusy) {
            if (tabs->GetSelection() == 1 && (appsChanged() || retryApps()))
                applyApps();
            else if (tabs->GetSelection() == 2 && costChanged())
                applyCost();
        }
        updateFooter();
    });
    close->Bind(wxEVT_BUTTON, [&](wxCommandEvent&) { dlg.Close(); });
    dlg.Bind(wxEVT_CLOSE_WINDOW, [&](wxCloseEvent& event) {
        if (!demo && event.CanVeto() && (appsChanged() || costChanged()) &&
            wxMessageBox(T("Discard unapplied changes and close?", "Закрыть окно без сохранения изменений?"),
                         dlg.GetTitle(), wxYES_NO | wxNO_DEFAULT | wxICON_WARNING, &dlg) != wxYES) {
            event.Veto();
            return;
        }
        dlg.EndModal(wxID_CLOSE);
    });
    auto lastQuery = Clock::now();
    auto live = [&] {
        updateFooter();
        if (!demo && activeAccount != appAccount) {
            activeAccount = appAccount;
            accountFilter.reset();
            if (!activeAccount.key.empty())
                accountFilter = activeAccount.key;
            display();
        }
        if (Clock::now() - lastQuery >= 30s && tabs->GetSelection() == 2) {
            query();
            lastQuery = Clock::now();
        }
        status->SetLabel(demo           ? T("Demo data", "Демонстрационные данные")
                         : prefs.appLog ? appStatus
                                        : T("Off", "Выключено"));
        status->SetToolTip(status->GetLabel());
        admin->Enable(!demo && appsEnabled() && !appAdapter.empty() &&
                      (needsElevation(appError) || appError == ERROR_CANCELLED));
        auto& p = profile();
        current->SetLabel("Windows  " + value(shown.profile) + "    " + meterStatus);
        if (p.autoMeter && meterError)
            current->SetLabel("Windows  " + value(shown.profile) + "    " +
                              (meterWaiting ? T("Waiting for the selected network", "Ожидание выбранной сети")
                                            : winError(meterError)));
        current->SetToolTip(current->GetLabel());
        original->SetLabel(T("Original  ", "Исходный режим  ") +
                           (p.meterOriginal.adapter.empty()
                                ? W("—")
                                : W(p.meterOriginal.profile) + "    " + costName(p.meterOriginal)));
        appLast->SetLabel(T("Last restored  ", "Последнее восстановление  ") +
                          (p.meterRestored ? W(utcTime(p.meterRestored)) : W("—")));
        restoreCost->Enable(!demo && !p.meterOriginal.adapter.empty());
    };
    tabs->Bind(wxEVT_NOTEBOOK_PAGE_CHANGED, [&](wxBookCtrlEvent& event) {
        if (event.GetSelection() == 0)
            display();
        if (event.GetSelection() == 1 && !restricted.empty())
            showRules(combined());
        if (event.GetSelection() == 2) {
            query();
            lastQuery = Clock::now();
        }
        live();
        event.Skip();
    });
    wxTimer timerLocal(&dlg);
    dlg.Bind(wxEVT_TIMER, [&](wxTimerEvent&) { live(); }, timerLocal.GetId());
    timerLocal.Start(1000);
    layoutRange();
    dlg.SetClientSize(FromDIP(wxSize(660, 540)));
    dlg.SetMinSize(FromDIP(wxSize(550, 420)));
    dlg.Layout();
    dlg.CentreOnParent();
    live();
    display();
    showResizable(dlg, "monitor");
    timerLocal.Stop();
    reportTimer.Stop();
    cancelRead.request_stop();
}
} // namespace quota
