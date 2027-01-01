#include "ui.h"
#include <dwmapi.h>
#undef small // rpcndr.h defines this as a type alias.
#include <wx/dcmemory.h>
#include <wx/dcbuffer.h>
#include <wx/weakref.h>
namespace quota {
wxPanel* Frame::quotaBar(wxWindow* parent, int height) {
    // The entire filled region changes with the width, even at a constant quota.
    auto w = new wxPanel(parent, wxID_ANY, wxDefaultPosition, FromDIP(wxSize(-1, height)),
                         wxTAB_TRAVERSAL | wxNO_BORDER | wxFULL_REPAINT_ON_RESIZE);
    w->SetBackgroundStyle(wxBG_STYLE_PAINT);
    w->Bind(wxEVT_PAINT, [this, w](wxPaintEvent&) {
        wxAutoBufferedPaintDC dc(w);
        auto area = w->GetClientSize();
        dc.SetBackground(wxBrush(wxColour("#DDE5E9")));
        dc.Clear();
        if (fill < 0) {
            dc.SetPen(wxPen(wxColour("#BAC6CF")));
            for (int x = 0; x < area.x + area.y; x += FromDIP(7))
                dc.DrawLine(x, 0, x - area.y, area.y);
        } else {
            dc.SetPen(*wxTRANSPARENT_PEN);
            dc.SetBrush(wxBrush(fillColor));
            dc.DrawRectangle(0, 0, int(fill * area.x + 0.5), area.y);
        }
    });
    return w;
}
wxString Frame::sizeText(double mb, int gbDecimals) {
    if (mb < 0)
        return W("—");
    bool gb = prefs.unit == 2 || (!prefs.unit && mb >= 1000);
    return gb ? wxString::Format("%.*f GB", gbDecimals, mb / 1000) : wxString::Format("%.2f MB", mb);
}
static wxString bar(double ratio) {
    return wxString(wxUniChar(0x2588), int(std::clamp(ratio, 0., 1.) * 14 + .5));
}
void Frame::renderDays(long n) {
    days->DeleteAllItems();
    const auto title = T("Daily usage", "По дням");
    dailyMessage.clear();
    dailyNote->UnsetToolTip();
    dailyUpdated->SetLabelText("");
    if (n < 0 || size_t(n) >= usageRows().size()) {
        dailyTitle->SetLabelText(title);
        if (!demo && historyReport.failed)
            dailyMessage = T("History unavailable", "История недоступна");
        else if (demo ? state.usageLoaded : historyReport.loaded)
            dailyMessage = T("No providers returned", "Сервер не вернул каналы");
        dailyNote->SetLabelText(dailyMessage);
        return;
    }
    const auto& carrier = usageRows()[n];
    dailyTitle->SetLabelText(title + W("   ·   ") + W(carrier.name));
    if (!carrier.dailyAsOf.empty())
        dailyUpdated->SetLabelText(T("Updated ", "Обновлено ") + W(carrier.dailyAsOf));
    switch (carrier.dailyStatus) {
    case DailyStatus::Empty:
        dailyMessage = T("No daily entries", "Список по дням пуст");
        break;
    case DailyStatus::Missing:
        dailyMessage = T("No history for this provider", "Нет истории по этому каналу");
        break;
    case DailyStatus::Unavailable:
        dailyMessage = T("History unavailable", "История недоступна");
        if (carrier.dailyHttp > 0)
            dailyMessage += wxString::Format(" (HTTP %d)", carrier.dailyHttp);
        break;
    case DailyStatus::Invalid:
        dailyMessage = T("Unrecognized history format", "Неизвестный формат истории");
        break;
    case DailyStatus::Partial:
        dailyMessage = T("Some entries could not be read", "Часть записей не распознана");
        break;
    case DailyStatus::Available:
        break;
    }
    if (carrier.dailyStale)
        dailyMessage = T("Stale", "Устарело");
    else if (!demo && historyReport.timedOut && carrier.dailyStatus == DailyStatus::Unavailable)
        dailyMessage = T("History timed out", "Тайм-аут истории");
    dailyNote->SetLabelText(dailyMessage);
    dailyNote->SetToolTip(dailyMessage);
    const auto& data = carrier.days;
    double peak = 0;
    for (auto& d : data)
        peak = std::max(peak, d.mb);
    for (auto& d : data) {
        auto j = days->InsertItem(days->GetItemCount(), W(d.date));
        days->SetItem(j, 1, sizeText(d.mb));
        days->SetItem(j, 2, bar(peak ? d.mb / peak : 0));
        days->SetItemTextColour(j, "#11796F");
    }
}
void Frame::renderLists() {
    auto& s = state;
    deviceTitle->SetLabel(T("Connected devices   ", "Подключено устройств   ") +
                          (s.devicesKnown ? wxString::Format("%d", int(s.devices.size())) : W("—")) +
                          (s.maxDevices > 0 ? wxString::Format(" / %d", s.maxDevices) : wxString()));
    long sel = devices->GetNextItem(-1, wxLIST_NEXT_ALL, wxLIST_STATE_SELECTED);
    auto keep = sel >= 0 ? devices->GetItemData(sel) : 0;
    if (!s.devicesKnown || !s.ownerKnown) {
        forgetComputerNames();
    } else {
        auto present = [&](Id id, const std::string& addressText) {
            return std::any_of(s.devices.begin(), s.devices.end(), [&](const Device& d) {
                return d.id == id && d.ip == addressText;
            });
        };
        std::erase_if(computerNames, [&](const auto& entry) { return !present(entry.first, entry.second.ip); });
        if (nameTarget.id && !present(nameTarget.id, nameTarget.ip))
            nameTarget = {};
    }
    devices->Freeze();
    devices->DeleteAllItems();
    const auto accountList =
        prefs.whitelists.empty() ? prefs.whitelists.end() : prefs.whitelists.find(trafficAccountKey());
    for (auto& d : s.devices) {
        const bool localSession = d.id == s.sessionId && own();
        const auto deviceAddress =
            localSession || accountList != prefs.whitelists.end() ? normalizeIp(d.ip) : std::string{};
        const bool here = localSession && (d.ip == ip || (!deviceAddress.empty() && deviceAddress == normalizeIp(ip)));
        auto name = here ? T("This PC", "Этот ПК") : T("Device", "Устройство");
        const auto computer = computerNames.find(d.id);
        if (!here && computer != computerNames.end() && computer->second.ip == d.ip && !computer->second.name.empty())
            name = W(computer->second.name);
        if (!here && accountList != prefs.whitelists.end()) {
            const auto& entries = accountList->second;
            const auto entry = entries.find(deviceAddress);
            if (entry != entries.end() && !entry->second.empty())
                name = W(entry->second);
        }
        auto j = devices->InsertItem(devices->GetItemCount(), name);
        devices->SetItemData(j, d.id);
        devices->SetItem(j, 1, W(d.ip));
        const auto mac = peerMacs.find(d.ip);
        devices->SetItem(j, 2, mac == peerMacs.end() ? W("—") : W(mac->second));
        devices->SetItem(j, 3, value(d.since));
        devices->SetItem(j, 4, duration(d.remaining));
        if (here)
            devices->SetItemTextColour(j, "#007364");
        if (keep == static_cast<wxUIntPtr>(d.id))
            devices->SetItemState(j, wxLIST_STATE_SELECTED, wxLIST_STATE_SELECTED);
    }
    devices->Thaw();
    renderUsage();
}
void Frame::renderUsage() {
    // Restoring a row after polling must not count as a manual provider choice.
    wxEventBlocker block(totals, wxEVT_LIST_ITEM_SELECTED);
    long chosen = wxNOT_FOUND, active = wxNOT_FOUND;
    totals->Freeze();
    totals->DeleteAllItems();
    for (const auto& c : usageRows()) {
        auto j = totals->InsertItem(totals->GetItemCount(), W(c.name));
        if (c.id == selectedCarrier)
            chosen = j;
        if (c.id == state.carrierId)
            active = j;
        const bool current = !demo && c.id == state.carrierId;
        const double used = current ? (state.quotaKnown ? state.used : -1) : c.used;
        const double limit = current ? (state.quotaKnown ? state.limit : -1) : c.limit;
        totals->SetItem(j, 1, sizeText(used) + " / " + sizeText(limit));
        if (limit > 0 && used >= 0)
            totals->SetItem(j, 2, bar(used / limit) + wxString::Format(" %.0f%%", 100 * used / limit));
    }
    if (chosen == wxNOT_FOUND)
        chosen = active;
    if (chosen == wxNOT_FOUND && totals->GetItemCount())
        chosen = 0;
    if (chosen != wxNOT_FOUND) {
        const int flags = wxLIST_STATE_SELECTED | wxLIST_STATE_FOCUSED;
        totals->SetItemState(chosen, flags, flags);
        totals->EnsureVisible(chosen);
    }
    totals->Thaw();
    renderDays(chosen);
}
void Frame::refreshView() {
    auto& s = state;
    auto& f = profile();
    auto status = f.manualLogout   ? T("Signed out", "Вы вышли из аккаунта")
                  : s.foreign        ? T("Other account", "Другой аккаунт")
                  : s.quotaBlocked ? T("Quota limit", "Лимит квоты")
                  : f.loggedOut && !s.reachable && !f.trusted.empty() ? T("Sign in manually", "Войдите вручную")
                  : !s.reachable
                      ? (f.trusted.empty() ? T("Set up account", "Настройка аккаунта") : T("Offline", "Нет связи"))
                  : !s.authenticated ? T("Signed out", "Нет авторизации")
                  : !s.ownerKnown    ? T("Checking ownership", "Проверка владельца")
                  : s.connected      ? T("Connected", "Подключено")
                  : f.paused         ? T("Paused", "Пауза")
                                     : T("Disconnected", "Отключено");
    if (demo)
        status = "DEMO   /   " + status;
    headline->SetLabelText(status);
    detail->SetLabelText(W(f.name) + W("   ·   ") + T("Server channel: ", "Канал сервера: ") + value(s.provider));
    account->SetLabelText(value(s.vessel) + W("   ·   ") + value(s.email));
    auto endpoints =
        T("This PC: ", "Этот ПК: ") + value(ip) + T("   ·   Server: ", "   ·   Сервер: ") + value(remote);
    if (!s.version.empty())
        endpoints += T("   ·   Server version: ", "   ·   Версия сервера: ") + W(s.version);
    address->SetLabelText(probeInfo.empty() ? endpoints : probeInfo);
    address->SetToolTip(address->GetLabel());
    conditions->SetLabelText(
        W(f.server) + "    " + value(ip) + W("    ·    ") +
        (s.foreign  ? T("Read-only. Another user is online.", "Подключение другого пользователя защищено.")
         : f.paused ? T("Auto connect paused until reconnect or restart", "Пауза до подключения или перезапуска")
                    : value(s.period)));
    bool known = s.quotaKnown && s.volumeEnabled && s.used >= 0 && s.limit >= 0;
    double remain = known ? std::max(0., s.limit - s.used) : -1;
    int pct = known ? (s.limit > 0 ? int(std::clamp(remain / s.limit, 0., 1.) * 100) : 0) : -1;
    wxColour color(
        pct < 0 ? "#82909A"
                : W(prefs.colors[std::count_if(
                      prefs.thresholds.begin(), prefs.thresholds.end(), [pct](int v) { return pct > v; })]));
    if (!color.IsOk())
        color = wxColour("#008866");
    auto quotaText = [&](int gbDecimals) {
        if (s.quotaKnown && !s.volumeEnabled)
            return T("No volume limit", "Без лимита объёма");
        wxString text = T("Free quota left   ", "Осталось   ") + sizeText(remain, gbDecimals);
        if (known)
            text += " / " + sizeText(s.limit, gbDecimals) + wxString::Format("    %d%%", pct);
        return text;
    };
    const auto left = quotaText(3);
    small->SetLabelText(left);
    usage->SetLabelText(left + (known ? T("    Used  ", "    Расход  ") + sizeText(s.used) : wxString()));
    double fraction = known ? (s.limit > 0 ? std::clamp(remain / s.limit, 0., 1.) : 0) : -1;
    bool repaint = fill != fraction || fillColor != color;
    fill = fraction;
    fillColor = color;
    const auto quotaTip = known ? wxString::Format("%.2f MB / %.2f MB", remain, s.limit) : W("—");
    for (auto g : {gauge, smallGauge}) {
        if (repaint)
            g->Refresh(false);
        g->SetToolTip(quotaTip);
    }
    reset->SetLabelText(
        T("Quota resets in  ", "Обновление квоты через  ") + quotaCountdown(s.resetSeconds, ru) +
        (s.timeLeft >= 0 ? T("     Time quota  ", "     Лимит времени  ") + duration(s.timeLeft) : wxString()));
    auto elapsed = std::chrono::duration<double>(Clock::now() - sampleStart).count();
    if (!known || sampleCarrier != s.carrierId || samplePeriod != s.resetUtc || s.used < sampleUsed) {
        sampleStart = Clock::now();
        sampleUsed = s.used;
        sampleCarrier = known ? s.carrierId : 0;
        samplePeriod = s.resetUtc;
        elapsed = 0;
    }
    wxString forecast = T("Account estimate   —", "Прогноз по аккаунту   —");
    if (elapsed >= 120 && s.used > sampleUsed) {
        auto rate = (s.used - sampleUsed) / elapsed;
        forecast = T("Account ~ ", "Аккаунт ~ ") + sizeText(rate * 3600) +
                   T("/hour     Left ~ ", "/ч     Хватит на ~ ") + duration(int(std::min(2.e9, remain / rate)));
    }
    estimate->SetLabelText(forecast);
    auto time = T("Session   ", "Сессия   ") + duration(s.remaining);
    sessionTime->SetLabelText(time);
    smallTime->SetLabelText(time + T("    Next renewal   ", "    До продления   ") + duration(s.nextRenew));
    renewTime->SetLabelText(T("Next renewal   ", "До продления   ") + duration(s.nextRenew));
    last->SetLabelText(T("Last renewal   ", "Последнее продление   ") + value(s.lastRenew));
    bool ok = !busy(), can = ok && own(), open = can && s.connected;
    connect->Enable(ok && !s.connected && !s.foreign &&
                    (!s.authenticated || (can && s.quotaKnown && !s.quotaBlocked)));
    disconnect->Enable(open);
    renew->Enable(open && s.quotaKnown && !s.quotaBlocked);
    miniRenew->Enable(renew->IsEnabled());
    quick->Enable(open || connect->IsEnabled());
    quick->SetLabel(s.connected ? T("Disconnect", "Отключить") : T("Connect", "Подключить"));
    loginButton->Enable(ok && !s.authenticated);
    logout->Enable(ok && s.authenticated);
    change->Enable(ok && s.trusted && !f.username.empty());
    wallet->Enable(ok && s.authenticated);
    mail->Enable(s.trusted && s.webmail && !demo);
    kick->Enable(ok && s.devicesKnown && !s.devices.empty());
    refresh->Enable(ok && s.authenticated);
    readStats->Enable(ok && s.authenticated && !historyJob.valid());
    dailyNote->SetLabelText(historyJob.valid() && !historyStop->load() ? T("Loading…", "Загрузка…")
                            : usagePending ? (s.authenticated ? T("Waiting to refresh…", "Ожидание обновления…")
                                                              : T("Waiting for sign-in", "Ожидание входа"))
                                           : dailyMessage);
    auto summary = W(profile().server);
    if (!profile().username.empty())
        summary += W("   ·   ") + W(profile().username);
    if (profileSummary->GetValue() != summary) {
        profileSummary->ChangeValue(summary);
        profileSummary->SetToolTip(summary);
    }
    profiles->Enable(ok);
    auto msg = busy() && pending != Action::Tick ? T("Working…", "Выполняется…")
               : !s.message.empty()              ? W(s.message)
               : s.foreign
                   ? T("Local session belongs to another account", "Подключение ПК принадлежит другому аккаунту")
                   : status;
    footer->SetLabelText(msg + "    " + updated);
    footer->SetToolTip(msg);
    if (tray)
        updateTray(status, pct, color, quotaText(2));
}
void Frame::updateTray(wxString title, int percent, wxColour color, const wxString& quota) {
    auto tip = "Quota Desktop\n" + title + "   " + value(state.provider) + "\n" + quota + "\n" +
               smallTime->GetLabel();
    if (tip == lastTip)
        return;
    lastTip = tip;
    if (!prefs.tray) {
        tray->SetIcon(icon, tip.Left(126));
        return;
    }
    wxBitmap bitmap(32, 32, 24);
    wxMemoryDC dc(bitmap);
    dc.SetBackground(wxBrush(color));
    dc.Clear();
    auto text = prefs.tray == 2   ? (state.remaining < 0 ? W("?") : wxString::Format("%d", state.remaining / 60))
                : percent < 0     ? W("?")
                : prefs.tray == 1 ? wxString::Format("%d", percent)
                                  : wxString();
    dc.SetFont(
        wxFont(wxSize(0, text.size() >= 3 ? 16 : 21), wxFONTFAMILY_SWISS, wxFONTSTYLE_NORMAL, wxFONTWEIGHT_BOLD));
    dc.SetTextForeground(*wxWHITE);
    auto extent = dc.GetTextExtent(text);
    dc.DrawText(text, (32 - extent.x) / 2, (32 - extent.y) / 2);
    dc.SelectObject(wxNullBitmap);
    wxIcon status;
    status.CopyFromBitmap(bitmap);
    tray->SetIcon(status, tip.Left(126));
}
void Frame::capture() {
    if (IsIconized() || IsMaximized() || !IsShown())
        return;
    auto r = GetRect();
    if (r == placedRect)
        return;
    prefs.center = {r.x + r.width / 2, r.y + r.height / 2, true};
    placedRect = r;
}
static wxSize fittedSize(bool compact, int dpi, wxSize content, wxSize frame, wxSize available) {
    // The tallest notebook page sets the full window height at the current DPI.
    auto base = compact ? wxSize(412, 247) : wxSize(565, 0);
    wxSize target(MulDiv(base.x, dpi, 96), MulDiv(base.y, dpi, 96));
    target.IncTo(content + frame);
    target.DecTo(available);
    return target;
}
static wxRect centeredRect(WindowCenter center, wxSize size, const wxRect& area) {
    int x = std::clamp(center.x - size.x / 2, area.x, area.x + area.width - size.x);
    int y = std::clamp(center.y - size.y / 2, area.y, area.y + area.height - size.y);
    return {x, y, size.x, size.y};
}
static void restoreDialog(wxDialog& dialog, const DialogPlacement& saved) {
    if (saved.width <= 0 || saved.height <= 0 || saved.width > 65535 || saved.height > 65535 ||
        saved.dpi < 48 || saved.dpi > 960)
        return;
    WindowCenter center{saved.x, saved.y, true};
    int id = wxDisplay::GetFromPoint({center.x, center.y});
    const bool missing = id == wxNOT_FOUND;
    if (missing)
        id = wxDisplay::GetFromWindow(dialog.GetParent());
    const auto area = wxDisplay(id == wxNOT_FOUND ? 0u : unsigned(id)).GetClientArea();
    if (area.IsEmpty())
        return;
    if (missing)
        center = {area.x + area.width / 2, area.y + area.height / 2, true};
    // Move onto the target display before querying the dialog's DPI and minimum size.
    if (wxDisplay::GetFromWindow(&dialog) != id) {
        auto initial = dialog.GetSize();
        initial.DecTo(area.GetSize());
        dialog.SetSize(centeredRect(center, initial, area), wxSIZE_ALLOW_MINUS_ONE);
    }
    const int dpi = dialog.GetDPI().x;
    wxSize size(MulDiv(saved.width, dpi, saved.dpi), MulDiv(saved.height, dpi, saved.dpi));
    size.IncTo(dialog.GetMinSize());
    size.DecTo(area.GetSize());
    dialog.SetSize(centeredRect(center, size, area), wxSIZE_ALLOW_MINUS_ONE);
    dialog.Layout();
}

int showResizable(wxDialog& dialog, const char* key) {
    // Nested dialogs belong to the live frame, never to a settings draft.
    wxWindow* owner = dialog.GetParent();
    while (owner && !dynamic_cast<Frame*>(owner))
        owner = owner->GetParent();
    auto* frame = dynamic_cast<Frame*>(owner);
    if (!frame || frame->demo || !dialog.HasFlag(wxRESIZE_BORDER))
        return dialog.ShowModal();
    wxWeakRef<Frame> live(frame);
    DialogPlacement before;
    if (auto it = frame->prefs.dialogs.find(key); it != frame->prefs.dialogs.end()) {
        before = it->second;
        restoreDialog(dialog, before);
    }
    // Keep the in-memory copy current for Windows shutdown. Write on close, not during a drag.
    auto remember = [live, &dialog, name = std::string(key)] {
        if (!live || live->closing || dialog.IsIconized() || dialog.IsMaximized())
            return;
        const auto rect = dialog.GetRect();
        if (!rect.IsEmpty() && wxDisplay::GetFromWindow(&dialog) != wxNOT_FOUND)
            live->prefs.dialogs[name] = {rect.x + rect.width / 2, rect.y + rect.height / 2,
                                         rect.width, rect.height, dialog.GetDPI().x};
    };
    auto capture = [remember, &dialog](wxEvent& event) {
        event.Skip();
        if (dialog.IsShown())
            remember();
    };
    dialog.Bind(wxEVT_MOVE, capture);
    dialog.Bind(wxEVT_SIZE, capture);
    const int result = dialog.ShowModal();
    if (live && !live->closing) {
        remember();
        const auto it = live->prefs.dialogs.find(key);
        if (it != live->prefs.dialogs.end() && it->second != before)
            live->save();
    }
    return result;
}

void Frame::position(bool keepLocation) {
    if (IsIconized())
        return;
    capture();
    auto& center = prefs.center;
    mini->Show(prefs.compact);
    book->Show(!prefs.compact);
    mode->SetLabel(prefs.compact ? T("Full", "Полный") : T("Compact", "Компактный"));
    int id = center.valid ? wxDisplay::GetFromPoint({center.x, center.y}) : wxNOT_FOUND;
    if (id == wxNOT_FOUND) {
        id = keepLocation ? wxDisplay::GetFromWindow(this) : 0;
        if (id == wxNOT_FOUND)
            id = 0;
        center.valid = false;
    }
    auto area = wxDisplay(unsigned(id)).GetClientArea();
    if (!center.valid)
        center = {area.x + area.width / 2, area.y + area.height / 2, true};
    if (!keepLocation && wxDisplay::GetFromWindow(this) != id)
        Move(area.x + (area.width - GetSize().x) / 2, area.y + (area.height - GetSize().y) / 2);

    // Recompute the natural size from all pages, not just the selected tab.
    // Restore coordinates only: saved pixel sizes can be from another DPI.
    wxSize pageSize(0, 0);
    for (size_t i = 0; i < book->GetPageCount(); ++i) {
        auto* page = static_cast<wxScrolledWindow*>(book->GetPage(i));
        page->SetScrollRate(FromDIP(12), FromDIP(12));
        pageSize.IncTo(page->GetSizer()->GetMinSize());
    }
    auto minBook = book->CalcSizeFromPage(pageSize);
    book->SetMinSize(minBook);
    mini->SetMinSize(mini->GetSizer()->GetMinSize());
    auto minimum = root->GetSizer()->GetMinSize();
    // On short screens the notebook pages scroll inside the work area.
    book->SetMinSize({1, 1});
    auto size = fittedSize(prefs.compact, GetDPI().x, minimum, GetSize() - GetClientSize(), area.GetSize());
    SetSize(centeredRect(center, size, area));
    placedRect = GetRect();
    Layout();
    root->Layout();
    if (!prefs.compact) {
        for (size_t i = 0; i < book->GetPageCount(); ++i) {
            auto page = book->GetPage(i);
            page->Layout();
            page->FitInside();
        }
    }
    // The notebook and footer move over the old compact controls on Windows.
    // Repaint their final child rectangles once all deferred moves have settled.
    if (updatePanel->IsShown())
        updatePanel->Layout();
    if (IsShown())
        RedrawWindow(HWND(root->GetHandle()), nullptr, nullptr,
                     RDW_INVALIDATE | RDW_ERASE | RDW_ALLCHILDREN | RDW_UPDATENOW);
}
void Frame::layoutTests() {
    auto check = [](bool ok) {
        if (!ok)
            throw std::runtime_error("Window layout test failed");
    };
    check(!(GetWindowStyleFlag() & (wxRESIZE_BORDER | wxMAXIMIZE_BOX)));
    const int nativeDpi = GetDPI().x;
    auto frame = GetSize() - GetClientSize();
    for (bool compact : {false, true}) {
        if (compact != prefs.compact)
            toggle();
        const auto details = detail->GetRect();
        check(mode->GetRect().GetRight() + 10 == mode->GetParent()->GetClientSize().x - 1);
        check(pin->GetRect().GetRight() < mode->GetRect().GetLeft());
        check(headline->GetRect().GetRight() < pin->GetRect().GetLeft());
        check(mode->GetRect().GetBottom() < details.GetTop() && pin->GetRect().GetBottom() < details.GetTop());
        check(details.GetLeft() == headline->GetRect().GetLeft());
        const auto sample = T("Aurora Charter @Bridge   ·   Server channel: Starlink",
                              "Aurora Charter @Bridge   ·   Канал сервера: Starlink");
        check(details.width >= detail->GetTextExtent(sample).x);
        wxSize pages(0, 0);
        for (size_t i = 0; i < book->GetPageCount(); ++i) {
            auto page = book->GetPage(i);
            pages.IncTo(page->GetSizer()->GetMinSize());
            if (!compact) {
                book->ChangeSelection(i);
                page->Layout();
                page->FitInside();
                auto space = page->GetVirtualSize();
                const auto area = wxDisplay(this).GetClientArea();
                if (GetSize().y < area.height && GetSize().x < area.width) {
                    check(page->GetClientSize().y >= page->GetSizer()->GetMinSize().y);
                    check(space.y <= page->GetClientSize().y);
                }
                for (auto* child : page->GetChildren()) {
                    auto r = child->GetRect();
                    check(r.x >= 0 && r.y >= 0 && r.GetRight() < space.x + 2 && r.GetBottom() < space.y + 2);
                }
            }
        }
        book->SetMinSize(book->CalcSizeFromPage(pages));
        auto base = root->GetSizer()->GetMinSize();
        book->SetMinSize({1, 1});
        // Project measured native control sizes to a DPI matrix without changing
        // Windows display settings. Exercise work-area clamping and negative origins.
        for (int dpi : {96, 120, 144, 168, 192}) {
            auto scale = [&](wxSize size) {
                return wxSize(MulDiv(size.x, dpi, nativeDpi), MulDiv(size.y, dpi, nativeDpi));
            };
            const auto sampleWidth = scale(detail->GetTextExtent(sample)).x;
            const int sideSpace = scale(wxSize(frame.x + root->GetClientSize().x - details.width, 0)).x;
            auto required = scale(base) + scale(frame);
            for (auto area : {wxRect(0, 0, 1366, 728), wxRect(-1920, 0, 1920, 1040), wxRect(0, 0, 2560, 1400)}) {
                auto size = fittedSize(compact, dpi, scale(base), scale(frame), area.GetSize());
                check(size.x >= std::min(area.width, required.x) && size.y >= std::min(area.height, required.y));
                check(size.x - sideSpace >= sampleWidth);
                if (!compact)
                    check(size.y == std::min(area.height, required.y));
                WindowCenter mid{area.x + area.width / 2, area.y + area.height / 2, true};
                auto r = centeredRect(mid, size, area);
                check(area.Contains(r) && r.x + r.width / 2 == mid.x && r.y + r.height / 2 == mid.y);
                check(area.Contains(centeredRect({area.x + 1, area.y + 1, true}, size, area)));
                check(area.Contains(centeredRect({area.GetRight(), area.GetBottom(), true}, size, area)));
            }
        }
    }
    toggle();
    book->ChangeSelection(0);
}
void Frame::toggle() {
    if (IsMaximized())
        Maximize(false);
    capture();
    prefs.compact = !prefs.compact;
    position();
    save();
}
void Frame::restore() {
    const auto hwnd = HWND(GetHandle());
    Iconize(false);
    Show();
    // A launcher can hide the native window even when wxWidgets believes it is shown.
    if (!::IsWindowVisible(hwnd) || ::IsIconic(hwnd))
        Restore();
    Raise();
    SetForegroundWindow(hwnd);
}
void Frame::positionHelp() {
    if (!helpButton || closing)
        return;
    const auto frame = HWND(GetHandle());
    if (!::IsWindowVisible(frame) || ::IsIconic(frame) || !::IsWindowEnabled(frame)) {
        ::ShowWindow(helpButton, SW_HIDE);
        return;
    }
    RECT bounds{}, strip{};
    ::GetWindowRect(frame, &bounds);
    POINT client{};
    ::ClientToScreen(frame, &client);
    int right = client.x + GetClientSize().x - FromDIP(138);
    if (SUCCEEDED(DwmGetWindowAttribute(frame, DWMWA_CAPTION_BUTTON_BOUNDS, &strip, sizeof(strip))) &&
        strip.left > 0 && strip.right > strip.left)
        right = bounds.left + strip.left;
    const int side = FromDIP(18);
    RECT current{};
    ::GetWindowRect(helpButton, &current);
    if (current.right - current.left != side) {
        auto shape = CreateEllipticRgn(0, 0, side + 1, side + 1);
        if (!::SetWindowRgn(helpButton, shape, FALSE))
            DeleteObject(shape);
    }
    const int x = right - FromDIP(23) - side / 2;
    const int y = client.y - FromDIP(15) - side / 2;
    ::SetWindowPos(helpButton, nullptr, x, y, side, side, SWP_NOACTIVATE | SWP_NOZORDER | SWP_SHOWWINDOW);
}
WXLRESULT Frame::MSWWindowProc(WXUINT m, WXWPARAM w, WXLPARAM l) {
    if (m == WM_DRAWITEM && helpButton && l) {
        auto draw = reinterpret_cast<DRAWITEMSTRUCT*>(l);
        if (draw->hwndItem == helpButton) {
            auto dc = draw->hDC;
            auto rect = draw->rcItem;
            const auto saved = SaveDC(dc);
            SetDCBrushColor(dc, (draw->itemState & ODS_SELECTED) ? RGB(0, 97, 83) : RGB(18, 75, 99));
            FillRect(dc, &rect, HBRUSH(GetStockObject(DC_BRUSH)));
            SetBkMode(dc, TRANSPARENT);
            SetTextColor(dc, RGB(255, 255, 255));
            auto font = GetFont().Bold();
            SelectObject(dc, font.GetResourceHandle());
            DrawTextW(dc, L"?", 1, &rect, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
            RestoreDC(dc, saved);
            return TRUE;
        }
    }
    if (m == WM_COMMAND && helpButton && HWND(l) == helpButton && HIWORD(w) == BN_CLICKED) {
        CallAfter([this] { helpMenu(); });
        return 0;
    }
    if (m == WM_WINDOWPOSCHANGED || m == WM_DPICHANGED || m == WM_ENABLE || m == WM_SHOWWINDOW) {
        const auto result = wxFrame::MSWWindowProc(m, w, l);
        if (m == WM_SHOWWINDOW && !w && helpButton)
            ::ShowWindow(helpButton, SW_HIDE);
        else
            positionHelp();
        return result;
    }
    if (m == WM_SYSCOMMAND && (w & 0xfff0) == SC_MINIMIZE && root && !closing) {
        capture();
        save();
    }
    if (m == WM_EXITSIZEMOVE && root && !closing) {
        capture();
        save();
    }
    if (m == WM_APP + 74) {
        restore();
        return 0;
    }
    if (m == WM_DESTROY && powerEvents) {
        UnregisterSuspendResumeNotification(powerEvents);
        powerEvents = nullptr;
    }
    if (m == WM_POWERBROADCAST && w == PBT_APMSUSPEND && !demo && !testing && !closing) {
        beginSleep();
        return TRUE;
    }
    if (m == WM_POWERBROADCAST && (w == PBT_APMRESUMEAUTOMATIC || w == PBT_APMRESUMESUSPEND) &&
        !demo && !testing && !closing)
        resumeSleep(w == PBT_APMRESUMEAUTOMATIC);
    return wxFrame::MSWWindowProc(m, w, l);
}
} // namespace quota
