#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#include <iphlpapi.h>
#include "ui.h"
#include <wx/msgdlg.h>
#include <objbase.h>
#include <ctime>
#include <wx/dcbuffer.h>
#include "exclusion_dialog.h"
#include <cmath>

namespace quota {
namespace {
std::string interfaceKey(const std::string& adapter) {
    MIB_IF_ROW2 row{};
    GUID id{};
    if (adapter.size() != 38 || FAILED(CLSIDFromString(W(adapter).wc_str(), &id)) ||
        ConvertInterfaceGuidToLuid(&id, &row.InterfaceLuid) || GetIfEntry2(&row) ||
        row.OperStatus != IfOperStatusUp)
        return {};
    return adapter + std::string(reinterpret_cast<const char*>(&row.NetworkGuid), sizeof(GUID));
}
wxString winError(unsigned long code) {
    return wxString::Format("Win32 %lu  ", code) + wxSysErrorMsg(code);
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
            if (!err && !sameMeteredNetwork(meterRequest, current))
                err = ERROR_NETWORK_UNREACHABLE;
            if (!err && !isMetered(current)) {
                err = setMetered(meterRequest, true);
                if (!err) {
                    p.meterRestored = std::time(nullptr);
                    save();
                    auto message = T("Metered connection restored", "Лимитное подключение восстановлено");
                    record(1, message);
                    if (p.meterNotify && prefs.notify && tray)
                        tray->ShowBalloon("Quota Desktop", message);
                }
            }
            meterStatus = err ? winError(err) : T("Metered", "Лимитное");
            if (err && err != meterError)
                record(2, T("Metered connection: ", "Лимитное подключение: ") + meterStatus);
            meterError = err;
        }
    }
    if (!p.autoMeter || p.meterOriginal.adapter.empty() || p.meterOriginal.adapter != monitorAdapter())
        return;
    if (time >= nextMeterNetwork) {
        nextMeterNetwork = time + 2s;
        auto key = interfaceKey(p.meterOriginal.adapter);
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
void Frame::monitorApps(bool stop, bool elevate) {
    if (demo)
        return;
    try {
        const auto target = (!stop && appsEnabled()) ? monitorAdapter() : std::string{};
        const auto utc = Id(std::time(nullptr));
        if (appWriter && appWriter->takeError())
            trafficError();
        if (appAdapter != target || elevate || cachedRules != prefs.appRules) {
            if (!appAdapter.empty()) {
                const bool restart = appAdapter != target || elevate;
                if (restart)
                    collector.stop();
                auto tail = collector.drain();
                if (tail.error && tail.error != appError) {
                    record(2, T("Collector stopped: ", "Сборщик остановлен: ") + winError(tail.error));
                    ++tail.lostBuffers;
                }
                accumulateApps(appMinutes, std::move(tail), appFilters, utc, appTimeline);
                flushApps(INT64_MAX);
                if (restart) {
                    appAdapter.clear();
                    scheduledCollector = false;
                    appRunning = false;
                    appError = 0;
                }
            }
            if (!target.empty() && cachedRules != prefs.appRules) {
                appFilters = exclusions(prefs.appRules);
                cachedRules = prefs.appRules;
            }
            if (!target.empty() && appAdapter.empty()) {
                TaskStatus task = TaskStatus::Missing;
                const bool scheduled = !elevate && !collectorTaskStatus(task) && task == TaskStatus::Enabled;
                debugLog->add(scheduled ? "collector launch=task"
                              : elevate ? "collector launch=admin"
                                        : "collector launch=user");
                scheduledCollector = scheduled;
                appTimeline.select(utc, own() && state.connected ? appAccount : AppAccount{});
                collector.start(target, elevate, scheduled);
                appAdapter = target;
            }
        }
        if (target.empty()) {
            appDns.reset();
            appFilters.clear();
            cachedRules.clear();
            if (stop || !prefs.appLog)
                appWriter.reset();
            appStatus = prefs.appLog ? T("Waiting for an adapter", "Ожидание адаптера") : T("Off", "Выключено");
            return;
        }
        auto batch = collector.drain();
        appRunning = batch.running;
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
        if (appRunning) {
            const auto missing = appDns.poll(appFilters, target);
            if (missing)
                appStatus += T(" • DNS names awaiting resolution ", " • Имена без IP-адреса ") +
                             std::to_string(missing);
        }
        // A final batch can contain flows captured just before the adapter went down.
        accumulateApps(appMinutes, std::move(batch), appFilters, utc, appTimeline);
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
int Frame::collectorConsent(wxWindow* parent, TaskMode action, bool allowOnce) {
    wxString text, verb;
    switch (action) {
    case TaskMode::Install:
        verb = T("Install", "Установить");
        text = T(
            "Only per-application usage needs this collector. Windows will ask for administrator permission.\n\n"
            "Install copies QuotaCollector.exe to Program Files and creates an on-demand task for your Windows "
            "account. "
            "It starts the collector with elevated rights while monitoring is on. Quota Desktop keeps its "
            "normal permissions.\n\n"
            "Local history keeps app names, byte totals and the verified Dualog account name and ID for 31 days. "
            "Packet contents are never stored. "
            "You can disable or remove the task in General settings.",
            "Сборщик нужен только для расхода по приложениям. Windows запросит права администратора.\n\n"
            "При установке QuotaCollector.exe будет скопирован в Program Files. В планировщике появится задание "
            "для вашей учётной записи Windows. Оно запускает сборщик с повышенными правами по запросу "
            "программы. Сама Quota Desktop продолжит работать с обычными правами.\n\n"
            "На ПК 31 день хранятся имена программ, объёмы трафика, имя и идентификатор подтверждённого аккаунта "
            "Dualog. Содержимое пакетов не записывается. "
            "Отключить или удалить задание можно в общих настройках.");
        if (allowOnce)
            text += T("\n\nRun once starts only the collector as administrator without installing anything.",
                      "\n\n«Запустить разово» повышает права только для этого запуска сборщика без установки.");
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
                           (allowOnce ? wxYES_NO : wxOK) | wxCANCEL | wxCANCEL_DEFAULT | wxICON_WARNING);
    if (allowOnce)
        prompt.SetYesNoCancelLabels(verb, T("Run once", "Запустить разово"), wxID_CANCEL);
    else
        prompt.SetOKCancelLabels(verb, wxID_CANCEL);
    auto choice = prompt.ShowModal();
    return choice == wxID_YES ? wxID_OK : choice;
}
bool Frame::collectorResult(wxWindow* parent, DWORD error) {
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
bool Frame::applyMonitoring(wxWindow* parent, const std::string& rules, bool enable) {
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
    if (activate && !target.empty()) {
        monitorApps(true);
        appTimeline = {};
        appTimeline.select(std::time(nullptr), own() && state.connected ? appAccount : AppAccount{});
        TaskStatus task = TaskStatus::Missing;
#ifdef QUOTA_GUI_UPGRADE_TEST
        // A fixture must never start a system trace or elevate.
        const DWORD statusError = ERROR_SUCCESS;
        auto attempt = [](bool elevated) {
            AppBatch batch;
            batch.error = elevated ? ERROR_CANCELLED : ERROR_ACCESS_DENIED;
            return batch;
        };
        auto install = [] { return DWORD(ERROR_CANCELLED); };
#else
        const auto statusError = collectorTaskStatus(task);
        auto attempt = [&](bool elevated) {
            collector.start(target, elevated);
            return waitForCollector(
                parent, collector,
                elevated ? T("Starting collector…", "Запуск сборщика…")
                         : T("Checking collection permissions…", "Проверка доступа к сбору трафика…"));
        };
        auto install = [&] { return changeCollectorTask(TaskMode::Install, parent->GetHandle()); };
#endif
        if (statusError || task != TaskStatus::Enabled) {
            guard.pending = true;
            initial = attempt(false);
            if (needsElevation(initial.error)) {
                collector.stop();
                const bool canInstall =
                    !statusError && allowCollectorAction(TaskMode::Install, task, activate, false);
                int choice = canInstall ? collectorConsent(parent, TaskMode::Install, true) : wxID_NO;
                if (choice == wxID_OK) {
                    if (!collectorResult(parent, install()))
                        return false;
                    guard.pending = false;
                    installed = true;
                } else if (choice == wxID_NO) {
                    if (!canInstall &&
                        wxMessageBox(T("Run the traffic collector once as administrator? Windows will request "
                                       "permission. Nothing will be installed.",
                                       "Запустить сборщик разово с правами администратора? Windows запросит "
                                       "разрешение. Установки не будет."),
                                     "Quota Desktop", wxYES_NO | wxNO_DEFAULT | wxICON_WARNING, parent) != wxYES)
                        return false;
                    initial = attempt(true);
                } else
                    return false;
            }
            if (guard.pending) {
                if (!collectorResult(parent, initial.error))
                    return false;
                adopt = true;
            }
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
        cachedRules = rules;
        appFilters = exclusions(rules);
        guard.pending = false;
        appDns.poll(appFilters, target);
        accumulateApps(appMinutes, std::move(initial), appFilters, std::time(nullptr), appTimeline);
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
        debugLog->add("collector update check error=" + std::to_string(error));
        return;
    }
    if (status != TaskStatus::Enabled || !allowCollectorAction(TaskMode::Update, status, appsEnabled(), changed))
        return;
    monitorBusy = true;
    if (collectorConsent(this, TaskMode::Update) == wxID_OK) {
        if (scheduledCollector)
            monitorApps(true);
        collectorResult(this, changeCollectorTask(TaskMode::Update, GetHandle()));
    }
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
        collectorResult(&dlg, result);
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
    AppAccount activeAccount = appAccount;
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
         T("UTC. Click a day to see its hours. Click an hour for details, and again to reset. The graph excludes "
           "matching traffic. Dualog includes all devices on the account.",
           "Время UTC. Нажмите на день, чтобы открыть его по часам. Повторный щелчок по часу снимает выбор. "
           "График учитывает исключения. Dualog включает все устройства аккаунта."));
    AppReport summary;
    std::future<AppReport> reading;
    std::stop_source cancelRead;
    bool readPending = false;
    wxTimer reportTimer(&dlg);
    auto renderReport = [&] {
        if (!activeAccount.key.empty())
            summary.accounts[activeAccount.key] = activeAccount.label;
        if (accountFilter)
            summary.accounts.try_emplace(*accountFilter, S(accounts->GetStringSelection()));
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
        list->DeleteAllItems();
        std::vector<std::pair<std::string, AppBytes>> items(summary.totals.begin(), summary.totals.end());
        std::sort(items.begin(), items.end(),
                  [](const auto& a, const auto& b) { return a.second.counted() > b.second.counted(); });
        uint64_t total = 0;
        for (const auto& [name, a] : items) {
            auto index =
                list->InsertItem(list->GetItemCount(), name.empty() ? T("Unknown", "Неизвестно") : W(name));
            list->SetItem(index, 1, mbText(a.rx));
            list->SetItem(index, 2, mbText(a.tx));
            list->SetItem(index, 3, mbText(a.excluded));
            list->SetItem(index, 4, mbText(a.counted()));
            list->SetItem(index, 5, mbText(a.peak));
            auto peak = utcTime(a.peakUtc);
            list->SetItem(index, 6,
                          a.peak ? W((summary.range.days ? peak.substr(5, 5) + " " : "") + peak.substr(11, 5))
                                 : W("—"));
            total += a.counted();
        }
        list->SetColumnWidth(6, FromDIP(summary.range.days ? 108 : 64));
        list->Thaw();
        auto number = [](bool known, double amount) { return known ? wxString::Format("%.2f", amount) : W("—"); };
        const auto h = summary.range.selected < 0 ? -1 : summary.range.selected - summary.range.first;
        const bool known = h < 0 ? std::any_of(
                                       summary.known.begin(), summary.known.end(), [](bool v) { return v; })
                                 : summary.known[h];
        appTotals->SetLabel(T("Apps  ", "Приложения  ") + (known ? mbText(total) : W("—")) +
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
                reading = std::async(std::launch::async, readApps, trafficLogDirectory(), range, accountFilter,
                                     cancelRead.get_token());
                reportTimer.Start(50);
                return;
            }
            summary.range = range;
        } catch (...) {
            summary.incomplete = true;
        }
        renderReport();
    };
    auto display = [&] {
        summary = {};
        list->DeleteAllItems();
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
                if (!readPending)
                    summary = std::move(result);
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
    auto exclusionRow = row(box);
    label(apps, exclusionRow, T("Exclusions • one rule per line", "Исключения • по одному правилу на строку"),
          true, 1);
    auto rules = new wxTextCtrl(apps, wxID_ANY, W(prefs.appRules), wxDefaultPosition, FromDIP(wxSize(280, 92)),
                                wxTE_MULTILINE);
    button(apps, exclusionRow, T("Add exclusion…", "Добавить исключение…"),
           [&] { addExclusion(&dlg, rules, ru); });
    rules->SetMaxLength(8192);
    box->Add(rules, 1, wxEXPAND);
    note(apps, box,
         T("Examples for any EXE", "Примеры для любых EXE") +
             "\noutlook.exe\nsync.exe@192.168.1.10\n*@192.168.1.0/24\n*@dualog.pc\n" +
             T("Changes affect new samples only. Adapter and Dualog totals stay unchanged.",
               "Правила действуют на новые замеры. Счётчики адаптера и Dualog не меняются."));
    auto buttons = row(box);
    auto applyApps = button(apps, buttons, T("Apply", "Применить"), [&] {
        auto text = S(rules->GetValue());
        try {
            exclusions(text);
        } catch (const std::invalid_argument& e) {
            wxMessageBox(T("Invalid rule, line ", "Ошибка в правиле, строка ") + W(e.what()), "Quota Desktop",
                         wxOK | wxICON_WARNING, &dlg);
            return;
        }
        if (!applyMonitoring(&dlg, text, enable->GetValue()))
            enable->SetValue(prefs.appLog);
    });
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
    applyApps->Enable(!demo);
    button(apps, row(box), T("Task Scheduler…", "Планировщик заданий…"), [&] {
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
        auto err = adapter.empty() ? ERROR_NOT_CONNECTED : queryMetered(adapter, shown);
        meterStatus = err ? winError(err) : costName(shown);
    };
    query();
    auto netRow = row(body);
    auto applyCost = button(net, netRow, T("Apply", "Применить"), [&] {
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
        query();
    });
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
        if (auto err = setMetered(p.meterOriginal, false)) {
            wxMessageBox(winError(err), "Quota Desktop", wxOK, &dlg);
            return;
        }
        p.meterOriginal = {};
        p.meterRestored = 0;
        save();
        query();
    });
    button(net, netRow, T("Refresh", "Обновить"), [&] { query(); });
    applyCost->Enable(!demo);
    auto lastQuery = Clock::now();
    auto live = [&] {
        if (activeAccount != appAccount) {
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
        status->SetLabel(prefs.appLog ? appStatus : T("Off", "Выключено"));
        status->SetToolTip(status->GetLabel());
        admin->Enable(!demo && appsEnabled() && !appAdapter.empty() &&
                      (needsElevation(appError) || appError == ERROR_CANCELLED));
        auto& p = profile();
        current->SetLabel("Windows  " + value(shown.profile) + "    " + meterStatus);
        if (p.autoMeter && meterError)
            current->SetLabel("Windows  " + value(shown.profile) + "    " + winError(meterError));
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
    outer->Add(dlg.CreateButtonSizer(wxCLOSE), 0, wxALL | wxALIGN_RIGHT, 8);
    dlg.FindWindow(wxID_CLOSE)->SetLabel(T("Close", "Закрыть"));
    layoutRange();
    dlg.SetClientSize(FromDIP(wxSize(660, 540)));
    dlg.SetMinSize(FromDIP(wxSize(550, 420)));
    dlg.Layout();
    dlg.CentreOnParent();
    live();
    display();
    dlg.ShowModal();
    timerLocal.Stop();
    reportTimer.Stop();
    cancelRead.request_stop();
}
} // namespace quota
