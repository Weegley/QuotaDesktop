#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#include <iphlpapi.h>
#include "ui.h"
#include "collector_task.h"
#include <objbase.h>
#include <ctime>
#include <wx/dcbuffer.h>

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
void Frame::compareApps(const TrafficRow& row) {
    try {
        auto item = appComparison(row);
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
    while (!appMinutes.empty() && appMinutes.begin()->first < before) {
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
        const auto target = (!stop && prefs.appLog && prefs.trafficLog) ? monitorAdapter() : std::string{};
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
                accumulateApps(appMinutes, std::move(tail), appFilters, utc);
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
                collector.start(target, elevate, scheduled);
                appAdapter = target;
            }
        }
        if (target.empty()) {
            if (stop || !prefs.appLog)
                appWriter.reset();
            appStatus = prefs.appLog ? T("Waiting for an adapter", "Ожидание адаптера") : T("Off", "Выключено");
            return;
        }
        auto batch = collector.drain();
        appRunning = batch.running;
        if (batch.error && batch.error != appError) {
            record(2, T("Application monitoring: ", "Мониторинг приложений: ") + winError(batch.error));
            if ((batch.error == ERROR_ACCESS_DENIED || batch.error == ERROR_PRIVILEGE_NOT_HELD) && prefs.notify &&
                tray)
                tray->ShowBalloon("Quota Desktop",
                                  T("Data Usage → Monitoring: allow the collector to run as administrator.",
                                    "Расход → Мониторинг. Разрешите запуск сборщика от администратора."));
        }
        appError = batch.error;
        appStatus = appError        ? winError(appError)
                    : batch.waiting ? T("Waiting for an adapter", "Ожидание адаптера")
                    : appRunning    ? T("Running", "Идёт сбор")
                                    : T("Starting…", "Запуск…");
        accumulateApps(appMinutes, std::move(batch), appFilters, utc);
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

void Frame::offerCollectorUpdate() {
    if (demo || closing || monitorBusy)
        return;
    TaskStatus status{};
    bool changed = false;
    if (auto error = collectorTaskStatus(status, &changed)) {
        debugLog->add("collector update check error=" + std::to_string(error));
        return;
    }
    if (!changed)
        return;
    monitorBusy = true;
    if (wxMessageBox(T("Quota Desktop has a new traffic collector. Update the copy in Program Files now? "
                       "You can also update it later in Task Scheduler settings.",
                       "В Quota Desktop изменился сборщик трафика. Обновить его в Program Files сейчас? "
                       "Это можно сделать позже в настройках планировщика."),
                     "Quota Desktop", wxYES_NO | wxICON_QUESTION, this) == wxYES) {
        if (scheduledCollector)
            monitorApps(true);
        const auto error = changeCollectorTask(TaskMode::Update, GetHandle());
        if (error && error != ERROR_CANCELLED)
            tell(winError(error));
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
    hint->Wrap(FromDIP(425));
    body->Add(hint, 0, wxTOP | wxBOTTOM, 10);
    body->Add(dlg.CreateButtonSizer(wxCLOSE), 0, wxALIGN_RIGHT);
    TaskStatus status = TaskStatus::Missing;
    std::function<void()> refreshTask;
    auto applyTask = [&](TaskMode action) {
        if (monitorBusy || closing)
            return;
        if (action == TaskMode::Remove &&
            wxMessageBox(T("Delete the task and its installed collector? History will be kept.",
                           "Удалить задание и установленный сборщик? История сохранится."),
                         dlg.GetTitle(), wxYES_NO | wxNO_DEFAULT | wxICON_QUESTION, &dlg) != wxYES)
            return;
        monitorBusy = true;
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
        if (result && result != ERROR_CANCELLED)
            wxMessageBox(winError(result), dlg.GetTitle(), wxOK | wxICON_WARNING, &dlg);
    };
    auto installTask = button(&dlg, buttons, T("Install", "Установить"), [&] { applyTask(TaskMode::Install); }, 1);
    auto toggle = button(
        &dlg, buttons, T("Disable", "Отключить"),
        [&] { applyTask(status == TaskStatus::Enabled ? TaskMode::Disable : TaskMode::Enable); }, 1);
    auto removeTask = button(&dlg, buttons, T("Remove", "Удалить"), [&] { applyTask(TaskMode::Remove); }, 1);
    auto updateTask = button(&dlg, buttons, T("Update", "Обновить"), [&] { applyTask(TaskMode::Update); }, 1);
    refreshTask = [&] {
        bool changed = false;
        auto error = collectorTaskStatus(status, &changed);
        updateTask->Enable(!error && changed);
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
        installTask->Enable(!error && status == TaskStatus::Missing);
        toggle->Enable(!error && (status == TaskStatus::Enabled || status == TaskStatus::Disabled));
        toggle->SetLabel(status == TaskStatus::Disabled ? T("Enable", "Включить") : T("Disable", "Отключить"));
        removeTask->Enable(!error && status != TaskStatus::Missing);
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
    auto daysChoice = new wxChoice(usagePage, wxID_ANY);
    const Id today = std::time(nullptr) / 86400 * 86400;
    for (int i = 0; i <= 30; ++i)
        daysChoice->Append(W(utcTime(today - i * 86400).substr(0, 10)));
    daysChoice->SetSelection(0);
    controls->Add(daysChoice, 0, wxRIGHT, 6);
    auto hours = new wxChoice(usagePage, wxID_ANY);
    hours->Append(T("Entire day", "Все сутки"));
    for (int i = 0; i < 24; ++i)
        hours->Append(wxString::Format("%02d:00 UTC", i));
    hours->SetSelection(0);
    controls->Add(hours, 0, wxRIGHT, 6);
    auto appRefresh = new wxButton(usagePage, wxID_REFRESH, T("Refresh", "Обновить"));
    controls->Add(appRefresh);
    auto graph = new wxPanel(usagePage, wxID_ANY);
    graph->SetMinSize(FromDIP(wxSize(450, 104)));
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
         T("MB, UTC. Bars show hourly usage after exclusions. Click a bar for details. Dualog covers all devices. "
           "Estimates can differ from adapter counters.",
           "МБ, UTC. Столбцы показывают расход за час после исключений. Нажмите на час для детализации. Dualog "
           "учитывает все устройства. Оценка может отличаться от счётчика адаптера."));
    AppDay summary;
    auto display = [&] {
        try {
            summary = demo ? AppDay{}
                           : readApps(trafficLogDirectory(), today - daysChoice->GetSelection() * 86400,
                                      hours->GetSelection() - 1);
        } catch (...) {
            summary = {};
            summary.incomplete = true;
        }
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
            list->SetItem(index, 6, a.peak ? W(utcTime(a.peakUtc).substr(11, 5)) : W("—"));
            total += a.counted();
        }
        list->Thaw();
        auto number = [](bool known, double amount) { return known ? wxString::Format("%.2f", amount) : W("—"); };
        const auto h = hours->GetSelection() - 1;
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
                                               : T("All profiles on this PC. Completed minutes only.",
                                                   "Все профили этого ПК. Только завершённые минуты."));
    };
    graph->Bind(wxEVT_PAINT, [&](wxPaintEvent&) {
        wxAutoBufferedPaintDC dc(graph);
        dc.SetBackground(wxBrush(graph->GetBackgroundColour()));
        dc.Clear();
        auto size = graph->GetClientSize();
        auto max = *std::max_element(summary.hourly.begin(), summary.hourly.end());
        int base = size.y - dc.GetCharHeight() - 5;
        dc.SetPen(*wxTRANSPARENT_PEN);
        dc.SetTextForeground(graph->GetForegroundColour());
        for (int i = 0; i < 24; i++) {
            int x = i * size.x / 24;
            int height =
                summary.known[i]
                    ? std::max(2, int((base - 4) * (double(summary.hourly[i]) / std::max<uint64_t>(1, max))))
                    : 0;
            dc.SetBrush(wxBrush(hours->GetSelection() == i + 1 ? wxColour(44, 112, 190) : wxColour(0, 132, 109)));
            if (height)
                dc.DrawRectangle(x, base - height, std::max(1, (i + 1) * size.x / 24 - x - 2), height);
            if (i % 2 == 0)
                dc.DrawText(wxString::Format("%02d", i), x, base + 3);
        }
    });
    graph->Bind(wxEVT_LEFT_DOWN, [&](wxMouseEvent& e) {
        auto pos = std::clamp(e.GetX() * 24 / std::max(1, graph->GetClientSize().x), 0, 23) + 1;
        hours->SetSelection(hours->GetSelection() == pos ? 0 : pos);
        display();
    });
    daysChoice->Bind(wxEVT_CHOICE, [&](auto&) { display(); });
    hours->Bind(wxEVT_CHOICE, [&](auto&) { display(); });
    appRefresh->Bind(wxEVT_BUTTON, [&](auto&) { display(); });
    auto [apps, box] = page(T("Applications", "Приложения"));
    auto enable = check(apps, row(box),
                        T("Monitor applications on the active profile’s adapter",
                          "Собирать расход приложений на адаптере активного профиля"),
                        prefs.appLog);
    auto status = label(apps, row(box), " ", true, 1);
    note(apps, box,
         T("Also enables the traffic log. Windows may require permission for a separate collector. No traffic "
           "content or destination addresses are stored.",
           "Также включает журнал трафика. Windows может запросить разрешение для отдельного сборщика. Содержимое "
           "трафика и адреса назначения не сохраняются."));
    label(apps, row(box), T("Exclusions • one rule per line", "Исключения • по одному правилу на строку"), true,
          1);
    auto rules = new wxTextCtrl(apps, wxID_ANY, W(prefs.appRules), wxDefaultPosition, FromDIP(wxSize(280, 92)),
                                wxTE_MULTILINE);
    rules->SetMaxLength(8192);
    box->Add(rules, 1, wxEXPAND);
    note(apps, box,
         T("Examples for any EXE", "Примеры для любых EXE") +
             "\noutlook.exe\nsync.exe@192.168.1.10\n*@192.168.1.0/24\n" +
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
        auto next = prefs;
        next.appRules = text;
        next.appLog = enable->GetValue();
        next.trafficLog |= next.appLog;
        try {
            saveSettings(next, configPath());
        } catch (...) {
            wxMessageBox(T("Could not save settings", "Не удалось сохранить настройки"), "Quota Desktop", wxOK,
                         &dlg);
            return;
        }
        prefs = std::move(next);
        if (appError)
            monitorApps(true);
        monitorApps();
        trafficUpdate();
    });
    auto admin =
        button(apps, buttons, T("Run collector as administrator", "Запустить сборщик от администратора"), [&] {
            if (!demo && prefs.appLog && !monitorBusy) {
                monitorBusy = true;
                monitorApps(false, true);
                monitorBusy = false;
            }
        });
    applyApps->Enable(!demo);
    button(apps, row(box), T("Task Scheduler…", "Планировщик заданий…"), [&] {
        collectorSettings(&dlg);
    })->Enable(!demo);
    note(apps, box,
         T("For future launches without repeated prompts, install the collector in Task Scheduler. Turning off "
           "traffic logging stops collection.",
           "Чтобы не подтверждать запуск каждый раз, установите сборщик через планировщик. Отключение журнала "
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
        if (Clock::now() - lastQuery >= 30s && tabs->GetSelection() == 2) {
            query();
            lastQuery = Clock::now();
        }
        status->SetLabel(prefs.appLog ? appStatus : T("Off", "Выключено"));
        status->SetToolTip(status->GetLabel());
        admin->Enable(!demo && prefs.appLog && !appAdapter.empty() && appError != 0);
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
    dlg.SetClientSize(FromDIP(wxSize(660, 510)));
    dlg.SetMinSize(FromDIP(wxSize(550, 420)));
    dlg.Layout();
    dlg.CentreOnParent();
    live();
    display();
    dlg.ShowModal();
    timerLocal.Stop();
}
} // namespace quota
