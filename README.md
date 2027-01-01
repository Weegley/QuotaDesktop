# Quota Desktop

[![Build and Release](https://github.com/Weegley/QuotaDesktop/actions/workflows/WindowsRelease.yml/badge.svg)](https://github.com/Weegley/QuotaDesktop/actions/workflows/WindowsRelease.yml)
[![Release](https://img.shields.io/github/v/release/Weegley/QuotaDesktop)](https://github.com/Weegley/QuotaDesktop/releases/latest)
[![MIT](https://img.shields.io/badge/license-MIT-blue)](LICENSE)

**English** · [Русский](README_RU.md) · [Website](https://weegley.github.io/QuotaDesktop/)

Guides: [How to automatically renew a Dualog Quota session on Windows](https://weegley.github.io/QuotaDesktop/dualog-session/) · [How to monitor Dualog Quota data usage on Windows](https://weegley.github.io/QuotaDesktop/dualog-data-usage/).

A free, independent Dualog client for Windows 10 22H2 and Windows 11 x64, built for seafarers using Dualog Quota (formerly Crew Connection). The default ship server address is `dualog.pc`. Check your remaining quota and session time, renew sessions automatically and track usage by provider and day. Get alerts when a new device connects. Optional [traffic monitoring](#monitoring-this-pc) lets you compare this PC’s application traffic with usage across all devices on the account.

**[Download portable ZIP for Windows x64](https://github.com/Weegley/QuotaDesktop/releases/latest/download/QuotaDesktop-Windows-x64.zip)** · [Changelog](CHANGELOG.md) · [All releases](https://github.com/Weegley/QuotaDesktop/releases)

![Session and quota](docs/screenshots/internet-en.png)

![Compact mode](docs/screenshots/compact-en.png)

<details>
<summary>Devices, data usage, monitoring, profiles and general settings</summary>

![My Devices](docs/screenshots/devices-en.png)

![Data usage](docs/screenshots/usage-en.png)

![Application usage by hour and account](docs/screenshots/monitoring-en.png)

![Automatic local traffic filtering and exclusions by account and network](docs/screenshots/exclusions-en.png)

![Manage profiles and check the server](docs/screenshots/more-en.png)

![Edit server and credentials](docs/screenshots/profile-en.png)

![Disconnect this PC when deleting a profile](docs/screenshots/delete-en.png)

![General settings](docs/screenshots/settings-en.png)

</details>

Screenshots show the offline demo with fictional data.

## Getting started

Extract `Quota Desktop.exe` to a writable folder and run it. The ZIP contains a single executable. No installer or administrator privileges are required. To explore the interface offline, run `& ".\Quota Desktop.exe" --demo` in PowerShell. The demo runs separately and leaves your profile alone.

1. Open **Manage** and create or edit a profile to set the server, login and password. The summary on **Manage** is read-only and can be copied. The default server is `dualog.pc`. Use **Test connection** to query the ship information without signing in. If WinHTTP error 12030 recurs, try **Disable HTTP Keep-Alive** on the profile’s **Network** tab. Connections are reused by default. After a connection reset, the client can retry a GET once if the route is still verified. It logs the retry in DEBUG and never automatically repeats a POST at the transport layer. The option does not disable session renewal.
2. Verify the server and ship before entering your credentials. **HTTP sends passwords in clear text.** Only use it on a trusted network.
3. **Login** signs you into the account. **Connect** signs you in if needed, then starts an internet session after checking ownership and quota. Switching profiles on **Manage** keeps the tab open. Automatic connection is off initially. The client leaves sessions owned by another account alone.
4. **Disconnect** pauses automatic connections until you reconnect on this PC with the same account in the app or browser. Minimizing to the tray keeps the pause. Restarting the app restores the **Auto connect** setting from the profile. **Keep session alive** controls renewal independently. **Logout** stops automatic login until the app restarts. Auto login requires saved credentials. A rejected login still requires manual sign-in. Exiting from the tray stops monitoring and leaves the session running.

## Profiles and connections

- Under **Manage → Edit**, choose a physical adapter and optionally a saved Wi-Fi network. Requests to Dualog use the selected adapter without changing Windows routes. If the binding cannot be verified, the request is blocked.
- Copy a profile for LAN and Wi-Fi. Automatic selection prefers LAN among eligible profiles with a confirmed server, saved credentials and automatic login. A manual selection lasts until the network changes.
- Set login, connection, renewal, recovery, timeouts and data reserve per profile. Tray behavior, notifications and appearance are shared. Full and compact modes share a center point. Each resizable dialog, including Monitoring, remembers its own size and position across restarts and profiles. If a display is disconnected, the dialog returns to an available screen.
- Wi-Fi recovery uses saved Windows profiles without scanning nearby networks or requesting location. An unknown SSID cannot match a specific network. If Windows reports a manual disconnect, recovery pauses until you reconnect to that network on the same adapter.
- When deleting a profile with an active session on this PC, **Disconnect this PC** is checked by default. The profile is kept if Dualog cannot confirm disconnection. Clear the checkbox to remove only the local profile.
- **Remember credentials** saves the login and password when you click **OK** in **Manage → Edit**, even before login. Cancel discards edits. Automatic sign-in requires a successful manual login first. The password is protected with Windows DPAPI. Switching between a server name and an IP address keeps the saved password for the same login. Confirm the new address before signing in. Profile details and usernames are stored in `%LOCALAPPDATA%\QuotaDesktop\settings.json`. The optional application log is stored in `%LOCALAPPDATA%\QuotaDesktop\quota.log` (up to three daily files, UTC). Do not send diagnostic reports to Dualog.

- **Disconnect when entering sleep mode** is in **Manage → General settings → General** and applies to all profiles. It defaults to off. Upgrading preserves the active profile’s setting. When enabled, Quota Desktop tries to disconnect this PC’s active session before Windows sleeps. If the adapter powers down first, the server may keep the session open. On wake, the running client checks the network, session and quota before restoring a previously active connection, even with automatic connection off.

## Usage and limits

The server reports the active provider and quota period. Each time you open **Data Usage**, it shows the active provider’s daily history. Both tables refresh on opening and every minute while the tab is visible. The daily history shows the last successful refresh time. Click another row in the upper table to view that provider’s history without switching your connection. Traffic totals and estimates cover the whole account. The estimate needs at least two minutes of increasing usage.

Automatic renewal pauses if quota or session ownership is unknown or traffic is exhausted. Wallet protection can disconnect your own session when the reserve is reached. Delayed statistics may still result in charges. The wallet is read-only. Sign-On is a preview. Webmail and terms open in your browser without the application's cookies.

## Traffic diagnostics and new devices

**Manage → General settings → General** has two independent switches, both off by default. Changes take effect when you click **OK**. Monitoring uses the existing session and device polls, including while the window is hidden or compact. It never signs in, connects, disconnects devices or sends extra HTTP requests.

- **Notify when new devices connect** uses Windows tray notifications independently of the other notification switches. The first reliable list is the baseline. Your PC and listed IPs are silent. A confirmed departure followed by a return can trigger another alert. Missing or contradictory responses do not clear the baseline.
- **Whitelist** is available after sign-in. Add individual IPv4 or IPv6 addresses with optional descriptions, or choose a connected device. You can also right-click an entry in **My Devices**. Names and exclusions apply to this account on this ship. Your PC keeps its own label. All devices remain in the CSV.
- **Log traffic usage** writes a separate UTF-8 CSV with semicolons and decimal points. **Open log folder** opens `%LOCALAPPDATA%\QuotaDesktop\TrafficLogs`. Files named `traffic-YYYY-MM-DD.csv` use UTC days. The writer keeps 31 days while logging is enabled. Turning logging off leaves existing files intact. Treat logs as private because they include the account, addresses, interface details and descriptions.

With traffic logging enabled, Quota Desktop looks up listed PCs even in the tray. Otherwise it does so only while **My Devices** is visible. Each lookup uses the verified local IPv4 adapter and is cached for the device session. A successful lookup is logged immediately as `NameResolved` without affecting the next sample. An available NetBIOS name replaces the generic **Device** label. **This PC** and whitelist descriptions stay unchanged. The CSV column `DeviceNetBIOS` contains available IP/name pairs, including the local computer when connected. A name reported by a device is informational. Client isolation, a firewall or disabled NetBIOS may prevent a reply.

The `MAC` column shows the physical address of this PC or a directly reachable IPv4 neighbor from the Windows neighbor table. All connected physical adapters are considered. Matching IP addresses across different networks do not establish device identity. A dash means no address was confirmed. Locally assigned addresses may be randomized and cannot reliably identify a brand. With logging enabled, IP and MAC pairs are saved in `DeviceMAC` even in the tray. Existing daily CSV files use `Notes` until the next UTC day. A `MacResolved` event records an address learned between samples.

A **Sample** is recorded about once a minute, aligned with fresh quota reads where possible. Start, stop, account, carrier and membership changes have separate rows. An unavailable measurement is blank. Check `QuotaValid`, `DevicesValid`, `IntervalSeconds` and `Notes` before comparing. If a sample has no fresh quota, its adapter bytes still count once. The next valid sample reports the full change since the previous confirmed sample in `QuotaDeltaMB`. `DifferenceMB` uses all adapter bytes over that same span. `Notes` gives the longer quota interval in seconds. `IntervalSeconds` and the adapter deltas cover only the latest row interval. If adapter readings are interrupted, the comparison stays blank. A change of account, provider or quota period starts a new quota baseline. No intermediate connections can be detected if they begin and end between polls.

With traffic logging enabled, a clean exit, update or Windows shutdown saves the last readings in `TrafficLogs\traffic-resume.json` after CSV writes finish. The first verified reading for the same account, provider and quota period includes the change during the gap once, even if Wi-Fi returns late. This includes usage by other devices on the account. The log marks a continuous interval as `resumed after restart`. If adapter counters reset, `quota resumed after restart` marks account recovery only. The app leaves unavailable local totals and the difference blank. A crash can prevent saving the readings.

If Excel locks the CSV, the app retries writes and queues up to 64 records in memory. Close the CSV without saving changes before exiting Quota Desktop or restarting Windows. Readings may be lost if the queue fills or the lock persists through shutdown.

`DifferenceMB` subtracts received and sent bytes on the verified physical adapter (1 MB = 1,000,000 bytes) from the change in reported account usage. The adapter includes local traffic and may carry shared traffic. The account may cover several devices, and quota updates can lag. A positive difference alone cannot identify another user and never triggers an alert. Dualog supplies session IDs and IPs, without a stable hardware identifier or per-device byte totals. A changed or reassigned IP can affect detection. The Windows connection and manual disconnect commands use IPv4.

## Monitoring this PC

Open **Data Usage → Monitoring**. Both features are off by default.

- **Metered connection**. Check the Windows network name, enable automatic restoration and click **Apply**. The active profile saves the original setting for this network. Quota Desktop checks on startup, wake, reconnection, network changes and every 30 seconds. The panel shows current status and the last restoration time in UTC. Notifications are optional. Clearing the checkbox stops enforcement. **Restore original** restores the saved setting on the same network. Restore it before changing the binding. If Windows reports success but leaves the Wi-Fi setting unchanged, Quota Desktop retries with the Windows `netsh wlan` utility for the same adapter and profile, then checks the result. Windows policies may prevent changes. On Ethernet, Windows may apply the cost to the entire adapter.
- **Applications**. Enable monitoring and click **Apply**. This also enables the traffic log. If the task is missing, you can choose **Install**, **Without installation** or **Cancel** even with UAC turned off or the adapter disconnected. The built-in collector first uses the current permissions and asks before a one-time elevated launch. The running status shows whether the collector started through Task Scheduler, directly or directly with one-time elevation. Cancelling UAC preserves the previous settings. If the adapter appears later, use **Run collector as administrator** when needed. You may need to grant permission again after a restart or adapter switch. Disabling traffic logging stops the collector. Disabling only application monitoring leaves CSV logging enabled.
- **This PC**. Choose **Hourly** for a UTC date and a time range, or **Daily** for up to 31 dates. Click a day to open it by hour. Click an hour to filter the table and click again to clear the selection. The table shows received, sent, excluded and counted MB, plus the highest one-minute usage and its UTC time. The report opens on the verified Dualog account. Select another account for that day or all accounts on this PC. Profiles for the same account on the same server share history. Older records and traffic without a confirmed session or spanning a switch appear under **Unassigned / older records**. Adapter and account deltas belong to the hour they were sampled and may span downtime. Dualog includes other devices on the account.

**Task Scheduler** is available in general settings and on the Applications tab. To avoid repeated UAC prompts, click **Install** and confirm with your current Windows administrator account. Quota Desktop ships as a single EXE. Installing the optional task extracts a dedicated collector to a protected Program Files folder. The task runs on demand when monitoring is enabled. The collector exits with the client. No Windows password is stored.

**Disable** returns to manual elevation. **Enable** resumes scheduled launches. **Remove** deletes the task and its installed collector while keeping your history. After a built-in update, the client offers to replace a changed collector only when application monitoring and the task are enabled. You can still disable or remove the task when monitoring is off. You can use **Update** later. Task changes and file replacement may require UAC. Updating preserves the enabled or disabled state. The application log shows whether the collector was updated, already current, cancelled or unable to update.

**Apply** next to **Close** saves the current tab. An asterisk marks tabs with unsaved changes.

On supported Windows 11 systems, **Mobile hotspot ≈** shows connected clients’ IPv4 traffic on the selected shared adapter. Received and sent are from the clients’ perspective. **Excluded** includes exchanges with this PC and on-link networks. **Counted** estimates traffic routed through the selected uplink gateway. The chart and **Apps + hotspot** total include external traffic once. Do not add it to the adapter counter. The collector uses Windows Packet Monitor, stores only per-minute totals, and needs an active hotspot with identifiable clients. IPv6 and traffic before detection are not included. Even after you include all devices and external hotspot traffic, the total may differ slightly from Dualog’s figures. One possible reason is that the counters update at different times.

The updated collector shows dedicated `svchost.exe` services on separate rows. Shared or unidentified services and older records stay under **svchost.exe (unattributed)**. An exclusion for `svchost.exe` covers all these rows.

### Application traffic exclusions

Open **Data Usage → Monitoring → Applications** and click **Add exclusion**. Browse for an EXE, choose a running process or type its filename. Matching ignores case and folder paths.

**Exclude local traffic** is on by default. Quota Desktop detects the current IPv4 and IPv6 subnets of the monitored adapter for all accounts. When Wi-Fi, Ethernet or DHCP settings change, the filter follows the new subnets automatically. You do not need to add them by hand. Traffic to other private networks still counts unless a separate rule matches.

The same checkbox excludes link-local addresses, all multicast, including SSDP, mDNS, LLMNR and multicast video, and IPv4 limited broadcast. It affects application totals only. Adapter counters and Dualog usage stay unchanged. If the subnet is uncertain during a switch, traffic still counts unless another exclusion matches. Previously saved manual rules continue to apply even if you turn off the checkbox.

Use the upper text box for additional fixed ranges, one per line. For example, these two rules apply on any account over Wi-Fi and Ethernet.

```text
*@192.168.1.0/24
*@10.0.0.0/24
```

The **Restricted exclusions** table shows the rule, accounts and network. Select a row and click **Remove** to delete it. Click **Apply** to save. Each rule can have two independent conditions.

- **Accounts**. Select one or more verified Dualog accounts from known profiles and loaded history. Leave the selection empty for all accounts.
- **Network**. Choose all networks or one Windows network. For example, exclude Outlook for two work accounts on the office network only. Traffic still counts for your personal account or on another network. A restricted rule does not match if the required account or network is unknown.

In the destination picker, **Current network** adds the selected IPv4 and IPv6 subnets of the monitored adapter as fixed address ranges. To restrict the rule to a particular Windows network even when subnets overlap, also set **Network**. DNS rules check both A and AAAA records. Existing rules continue to apply across all accounts and networks.

To exclude only some traffic, select **Only specified destinations** and click **Add destination**. Choose an IP address, a network with a prefix length, or a DNS name. IPv4 and IPv6 are supported. You can also enter several destinations manually, one per line. Click **Add**, then **Apply**.

| Rule | Excluded | Still counted |
| --- | --- | --- |
| `outlook.exe` | All incoming and outgoing Outlook traffic | Other applications |
| `outlook.exe@dualog.pc` | Only Outlook traffic to and from `dualog.pc` | Outlook traffic to other addresses and all other applications |
| `*@dualog.pc` | All applications communicating with `dualog.pc` | Traffic to and from other addresses |
| `sync.exe@192.168.1.10` | Only sync.exe traffic to and from this IP | All other traffic |
| `*@192.168.1.0/24` | All applications communicating with this subnet | Traffic outside the subnet |

Each row is a separate example. Rules apply together to new samples across all profiles. A single match is enough. If `outlook.exe` is already listed, adding `outlook.exe@dualog.pc` will not narrow it. Replace the broader rule to exclude only local mail traffic. Multiple matches exclude the same bytes only once.

Quota Desktop saves DNS names and automatically refreshes their IP addresses using the monitored adapter’s DNS. The collector matches IP addresses, so other services sharing an IP also match. Until an address is known, traffic is counted normally.

**Exclusions affect application statistics only.** The **Excluded** column shows the amount deducted. **Counted** and the chart show usage after exclusions. Adapter counters and Dualog billing remain unchanged.

When you refresh the report, the monitor matches EXE names to currently running processes. Hover over a row for available file, company and version details. Right-click to copy details or open the file location. If several paths match, choose one. Paths are never stored in the history, so current details may differ from those on the selected date.

Files in `TrafficLogs\app-use-YYYY-MM-DD.jsonl` keep per-minute TCP and UDP totals for the active profile’s adapter for 31 UTC days. History includes executable names, volumes, adapter IDs and the verified account name and identifier. Packet contents and destination addresses are never written to these files. Processes with identical executable names are grouped. Protected or short-lived processes may appear as **Unknown**. Lost events make estimates incomplete.

## Updates and builds

Click **Check now** in **Manage → General settings**. The result is saved even if you cancel the settings dialog. If a newer version exists, **Update** opens the release notes. **Don't show again** keeps scheduled checks active and displays the version in the main window without a pop-up. Clear it in the update window to restore pop-ups. After updating, the app reopens the last tab and any General settings page used to start the update. Open **? → About** for the version, author and licenses. Choose **? → Release history** for releases on GitHub. F1 opens the same menu. Downloading requires confirmation. The update window shows the percentage and transferred size. A temporary failure triggers one retry. If the server supports byte ranges, you can resume a partial download until you exit the app. Cancelling discards the partial archive. Close the window during the download to cancel, or choose **Restart in background** to let the app finish and restart. For versions older than 1.0.12, replace the executable manually once because the file name changed. Exit from the tray before replacing it.

Run `& ".\Quota Desktop.exe" --verify-update` to check a newer archive without installation or a Dualog connection. Exit codes are 0 for a verified download, 3 for no update and 1 for failure.

Build with PowerShell 7, Visual Studio C++ x64 tools, the Windows SDK, CMake, Ninja and 7-Zip on PATH.

```powershell
pwsh -NoProfile -File scripts/build.ps1 -Test -Package
```

The script reuses `.deps`, fetches missing wxWidgets and nlohmann/json sources, checks their SHA-256 hashes and writes the EXE and ZIP to `dist`. Tests use local fixtures and a demo profile. Live password changes, Wi-Fi recovery and a clean Windows 10 installation require separate checks.

Set `BASE_VERSION` in CMakeLists.txt and write both languages under the matching `## vX.Y.Z` in [CHANGELOG.md](CHANGELOG.md). Local builds end in .0. The [workflow](.github/workflows/WindowsRelease.yml) uses the run number as the fourth component. Code pushes and manual runs on main publish the tested ZIP with only that section in the release notes. After publication the workflow replaces the pending heading with the full version and release link. A later build of the same base needs a fresh three-part section with only its own changes. Existing four-part entries stay intact. Documentation-only pushes skip the build.

[MIT license](LICENSE) · [Third-party notices](notices.txt)
