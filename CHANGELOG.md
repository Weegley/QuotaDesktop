## v1.1.31.41

> [v1.1.31.41](https://github.com/Weegley/QuotaDesktop/releases/tag/v1.1.31.41)

### What's new

- The chart and Apps + hotspot total now include external mobile hotspot traffic once. The adapter and Dualog counters stay separate.
- My Devices and traffic logs now show MAC addresses when Windows can confirm a local IPv4 neighbor. Existing daily CSV files use Notes until the next UTC day.

### Что нового

- График и итог «Приложения + хотспот» теперь учитывают внешний трафик хотспота один раз. Счётчики адаптера и Dualog остаются отдельными.
- Во вкладке «Устройства» и журнале трафика появились MAC-адреса доступных соседей IPv4. В уже созданном CSV они записываются в Notes до смены суток UTC.

## v1.1.30.40

> [v1.1.30.40](https://github.com/Weegley/QuotaDesktop/releases/tag/v1.1.30.40)

### What's new

- If Dualog ends an active session with NoQuota while its counters still show free traffic above the reserve, automatic reconnection now checks the quota again after 5 and 15 seconds, even without a server outage.
- A repeated quota refusal triggers a five-minute pause before fresh checks. Wallet protection, time limits and manual disconnects remain in effect.

### Что нового

- Если Dualog завершил активную сессию с кодом NoQuota, хотя остаток бесплатного трафика выше резерва, автовосстановление повторно проверяет квоту через 5 и 15 секунд. Теперь это работает и без сбоя связи с сервером.
- При повторном отказе по квоте клиент ждёт пять минут и заново проверяет показания. Защита кошелька, лимит времени и пауза после ручного отключения сохраняются.

## v1.1.30.39

> [v1.1.30.39](https://github.com/Weegley/QuotaDesktop/releases/tag/v1.1.30.39)

### What's new

- Fixed a traffic collector crash when the network adapter returns after sleep. Update the collector when prompted.
- While application monitoring is enabled, Quota Desktop retries a failed collector and a background instance restores the client after a crash. Normal exit and updates stop the watcher. Recovery never requests elevation.

### Что нового

- Исправлено падение сборщика трафика при восстановлении сетевого адаптера после сна. При появлении запроса обновите сборщик.
- При включённом мониторинге приложений Quota Desktop повторно запускает аварийно завершившийся сборщик, а фоновый экземпляр восстанавливает клиент после сбоя. При штатном выходе и обновлении наблюдатель отключается. Восстановление не запрашивает повышение прав.

## v1.1.30.38

> [v1.1.30.38](https://github.com/Weegley/QuotaDesktop/releases/tag/v1.1.30.38)

### What's new

- Monitoring now shows mobile hotspot clients’ IPv4 traffic separately on supported Windows 11 PCs. Local exchanges are excluded from the external estimate. Hotspot traffic is not added to the application total or chart.
- Update the traffic collector when prompted to enable hotspot monitoring.

### Что нового

- В мониторинге появилась отдельная строка для IPv4-трафика клиентов мобильного хотспота на поддерживаемых ПК с Windows 11. Локальный обмен исключается из оценки внешнего расхода. Трафик хотспота не прибавляется к сумме и графику приложений.
- Для учёта хотспота подтвердите обновление сборщика трафика при запросе.

## v1.1.29.37

> [v1.1.29.37](https://github.com/Weegley/QuotaDesktop/releases/tag/v1.1.29.37)

### What's new

- Application monitoring now holds startup events in memory for up to 60 seconds while verifying the previous Dualog session. Unconfirmed traffic stays unassigned.

### Что нового

- При запуске мониторинг приложений до 60 секунд хранит события в памяти. Если прежняя сессия Dualog подтверждена, ранний трафик учитывается на том же аккаунте. Иначе он остаётся без привязки.

## v1.1.29.36

> [v1.1.29.36](https://github.com/Weegley/QuotaDesktop/releases/tag/v1.1.29.36)

### What's new

- After a restart, Monitoring now attributes adapter traffic across sign-in to the verified account when the same session and adapter are confirmed.

### Что нового

- После перезапуска мониторинг относит трафик адаптера на границе входа к подтверждённому аккаунту, если сохранились сессия и сетевой адаптер.

## v1.1.29.35

> [v1.1.29.35](https://github.com/Weegley/QuotaDesktop/releases/tag/v1.1.29.35)

### What's new

- Manage replaces More. Edit the server and credentials in the profile editor. Switching or saving profiles keeps the current tab open.
- Connect signs you in when needed. When deleting a profile, you can disconnect this PC first. If Dualog cannot confirm disconnection, the profile is kept.
- Disconnect before sleep is now a general setting shared by all profiles. The active profile’s setting carries over on upgrade.
- The application log now reports traffic collector updates.

### Что нового

- Вкладка «Ещё» переименована в «Управление». Сервер и данные входа редактируются в профиле. При смене или сохранении профиля текущая вкладка остаётся открытой.
- «Подключить» при необходимости выполняет вход. При удалении профиля можно сначала отключить интернет на этом ПК. Если Dualog не подтвердит отключение, профиль сохранится.
- Отключение перед сном перенесено в общие настройки. При обновлении для всех профилей применяется значение активного профиля.
- Результат обновления сборщика трафика теперь виден в журнале программы.

## v1.1.28.34

> [v1.1.28.34](https://github.com/Weegley/QuotaDesktop/releases/tag/v1.1.28.34)

### What's new

- Quota Desktop now registers for Modern Standby notifications. The regular log shows sleep, wake, accepted disconnect requests and confirmed reconnections. Duplicate wake notifications no longer restart the session check.
- Monitoring shows Win32 error codes with English descriptions when available, regardless of the Windows display language.

### Что нового

- Quota Desktop теперь получает уведомления Modern Standby. В обычном журнале видны переход в сон, пробуждение, принятие запроса на отключение и восстановление подключения. Повторные уведомления о пробуждении больше не перезапускают проверку сессии.
- В окне мониторинга рядом с кодом ошибки Win32 выводится английское описание, если оно доступно, независимо от языка Windows.

## v1.1.28.33

> [v1.1.28.33](https://github.com/Weegley/QuotaDesktop/releases/tag/v1.1.28.33)

### What's new

- Enable “Disconnect when entering sleep mode” per profile. Quota Desktop tries to disconnect the active session before sleep and restores it after wake once the network and quota are verified, even with automatic connection off.
- Data Usage refreshes both tables on opening and every minute while visible. Daily history shows the last successful refresh time.
- Manual disconnection no longer triggers a connection loss warning. Removed duplicate connection log entries.

### Что нового

- В настройках профиля появилась опция «Отключаться при переходе в спящий режим». Перед сном программа пытается отключить активную сессию. После пробуждения она проверяет сеть и квоту и восстанавливает подключение даже при выключенном автоподключении.
- Обе таблицы на вкладке «Расход» обновляются при открытии и каждую минуту, пока вкладка видна. Рядом с историей по дням указано время последнего успешного обновления.
- При ручном отключении больше нет ложного предупреждения о потере связи. Убраны повторные записи о подключении в журнале.

## v1.1.27.32

> [v1.1.27.32](https://github.com/Weegley/QuotaDesktop/releases/tag/v1.1.27.32)

### What's new

- Daily usage loads in the background while session checks and renewals continue. The client waits up to 30 seconds for a response and retries once on timeout. If a refresh fails, the last successful history stays in memory and is marked as stale with its timestamp.
- After a Dualog outage (HTTP 503), the client rechecks a NoQuota session status when the same provider still reports free quota above the reserve. With automatic recovery enabled, two fresh readings five seconds apart allow one reconnect attempt. Confirmed quota and time limits remain in effect.

### Что нового

- История расхода по дням загружается в фоне, пока программа проверяет и продлевает сессию. Время ожидания ответа увеличено до 30 секунд. При тайм-ауте запрос повторяется один раз. Если обновить историю не удалось, программа показывает сохранённые в памяти данные с пометкой «Устарело» и временем загрузки.
- После сбоя Dualog (HTTP 503) программа перепроверяет статус NoQuota, если на том же канале остаток бесплатной квоты выше резерва. При включённом восстановлении связи две успешные проверки с интервалом в пять секунд разрешают одну попытку переподключения. Подтверждённые ограничения трафика и времени сохраняются.

## v1.1.27.31

> [v1.1.27.31](https://github.com/Weegley/QuotaDesktop/releases/tag/v1.1.27.31)

### What's new

- Quota Desktop retries a timed-out usage request once on a new connection if the network is still verified. If the timeout persists, the confirmed session stays visible. Connecting and renewing wait for fresh quota data.
- Fixed the session countdown and renewal confirmation when quota or device list responses are slow.

### Что нового

- При тайм-ауте запроса расхода Quota Desktop повторяет его один раз через новое соединение, если сеть по-прежнему подтверждена. При повторном тайм-ауте программа продолжает показывать подтверждённую сессию. Подключение и продление ждут свежих данных квоты.
- Исправлены обратный отсчёт сессии и подтверждение продления при задержках ответа с квотой или списком устройств.

## v1.1.27.30

> [v1.1.27.30](https://github.com/Weegley/QuotaDesktop/releases/tag/v1.1.27.30)

### What's new

- Monitoring shows program names when available. Hover for the current executable path, company and version. Right-click to open the file location or copy details.
- Update checks and downloads retry once after temporary network errors. Interrupted downloads can resume while the app stays open. The client verifies the byte range and the complete package before installing.
- When the selected adapter disconnects, the client waits for the network and gives Windows time to identify it before reporting a metered connection mismatch.

### Что нового

- Мониторинг показывает названия программ, если они доступны. Наведите курсор на строку, чтобы увидеть текущий путь к EXE, компанию и версию. Правой кнопкой можно открыть расположение файла или скопировать сведения.
- При временных сетевых ошибках проверка и загрузка обновления повторяются один раз. Прерванную загрузку можно продолжить до закрытия программы. Перед установкой проверяются диапазон полученных байтов и целостность всего архива.
- При отключении адаптера программа ждёт возвращения сети и даёт Windows время определить её перед предупреждением о несовпадении сети для лимитного подключения.

## v1.1.26.29

> [v1.1.26.29](https://github.com/Weegley/QuotaDesktop/releases/tag/v1.1.26.29)

### What's new

- Monitoring and eight other resizable dialogs now remember their size and position. They adjust to the display scale and stay on an available screen if a monitor is disconnected.
- Fixed Windows error 87 when restoring a metered Ethernet connection. Quota Desktop checks the active network and verifies the new setting after applying it.

### Что нового

- «Мониторинг» и ещё восемь окон запоминают свой размер и положение. При открытии учитывается масштаб экрана. Если монитор отключён, окно возвращается на доступный экран.
- Исправлена ошибка Windows 87 при восстановлении лимитного режима Ethernet. Программа проверяет активную сеть и результат изменения настройки.

## v1.1.25.28

> [v1.1.25.28](https://github.com/Weegley/QuotaDesktop/releases/tag/v1.1.25.28)

### What's new

- When you enable application monitoring without an installed task, you can choose to install the collector, use the built-in collector or cancel. The choice also appears when UAC is off or the adapter is unavailable.
- The Applications tab shows how the collector started. A one-time elevated launch requires confirmation.

### Что нового

- При включении мониторинга приложений без установленного задания можно установить сборщик, использовать встроенный или отменить включение. Выбор доступен и при отключённом UAC или недоступном адаптере.
- На вкладке «Приложения» виден способ запуска сборщика. Разовый запуск от администратора требует подтверждения.

## v1.1.24.27

> [v1.1.24.27](https://github.com/Weegley/QuotaDesktop/releases/tag/v1.1.24.27)

### What's new

- **Exclude local traffic** automatically follows the monitored adapter’s IPv4 and IPv6 subnets. No manual rules are needed when you switch networks. The checkbox keeps its previous setting and still covers multicast and limited broadcast.
- Fixed a gap in the quota bar when resizing the full or compact window.
- Existing manual exclusions remain in effect. Only application totals change. Adapter counters and Dualog usage are unaffected.

### Что нового

- Флажок **Исключать локальный трафик** автоматически учитывает текущие подсети IPv4 и IPv6 выбранного адаптера. При смене сети добавлять правила вручную больше не нужно. Прежнее состояние флажка сохраняется. Он по-прежнему исключает multicast и ограниченное широковещание.
- Исправлен разрыв полосы остатка квоты при изменении размера окна в полном и компактном режимах.
- Ручные исключения продолжают действовать. Меняется только расход приложений. Показания адаптера и списания Dualog остаются прежними.

## v1.1.23.26

> [v1.1.23.26](https://github.com/Weegley/QuotaDesktop/releases/tag/v1.1.23.26)

### What's new

- Under Monitoring → Applications, a new checkbox excludes multicast and limited broadcast from application totals by default. This includes SSDP, mDNS, LLMNR and multicast video. Turn it off to count this traffic. Manual exclusions remain in effect.

### Что нового

- В разделе «Мониторинг → Приложения» появился флажок «Исключать служебный внутрисетевой трафик». По умолчанию расход приложений не включает multicast и ограниченное широковещание, в том числе групповые запросы SSDP, mDNS, LLMNR и multicast-видео. Флажок можно снять, сохранив ручные исключения.

## v1.1.22.25

> [v1.1.22.25](https://github.com/Weegley/QuotaDesktop/releases/tag/v1.1.22.25)

### What's new

- Limit an exclusion to selected Dualog accounts, a Windows network, or both. Review these rules in a table. Existing rules still apply everywhere.
- Add the current adapter’s IPv4 and IPv6 subnets in one step. DNS exclusions handle IPv4-mapped IPv6 addresses.
- Update the collector to see individual Windows services when svchost.exe hosts a single identifiable service. Older records remain grouped.
- Apply now sits next to Close and saves the current monitoring tab. An asterisk marks unsaved changes.

### Что нового

- Исключения можно ограничить выбранными аккаунтами Dualog, одной сетью Windows или обоими условиями. Такие правила видны в отдельной таблице. Прежние правила продолжают действовать для всех аккаунтов и сетей.
- В мастере можно сразу добавить подсети IPv4 и IPv6 текущего адаптера. Исключения по DNS учитывают и адреса IPv4, записанные в формате IPv6.
- После обновления сборщика виден расход отдельных служб Windows, если службе можно однозначно сопоставить процесс svchost.exe. Старые записи остаются сгруппированными.
- Кнопка «Применить» рядом с «Закрыть» сохраняет текущую вкладку мониторинга. Звёздочка отмечает несохранённые изменения.

## v1.1.21.24

> [v1.1.21.24](https://github.com/Weegley/QuotaDesktop/releases/tag/v1.1.21.24)

### What's new

- Fixed automatic restoration of metered Wi-Fi when Windows reports success but leaves the connection unrestricted (Win32 1237). Quota Desktop retries on the same Wi-Fi profile and adapter and verifies the result.

### Что нового

- Исправлено восстановление лимитного Wi-Fi, когда Windows сообщала об успехе, но подключение оставалось безлимитным (Win32 1237). Программа повторяет попытку для того же профиля и адаптера, затем проверяет результат.

## v1.1.21.23

> [v1.1.21.23](https://github.com/Weegley/QuotaDesktop/releases/tag/v1.1.21.23)

### What's new

- Filter traffic by verified Dualog account, compare several days or select a range of UTC hours. The chart redraws correctly when resized and shows a scale on both sides.
- Add exclusions by executable, running process, IP address, subnet or DNS name. The monitored adapter refreshes DNS addresses automatically.
- The collector explains when it needs administrator permission. You can install the task, run once or cancel without changing your settings.

### Что нового

- В мониторинге можно выбрать аккаунт Dualog, сравнить несколько дней или указать диапазон часов UTC. График корректно меняет размер, шкала объёма видна с обеих сторон.
- В мастере исключений можно выбрать EXE или запущенный процесс, указать IP-адрес, подсеть или DNS-имя. Адреса для имён обновляются автоматически через выбранный адаптер.
- Перед запросом прав администратора программа объясняет, зачем они нужны сборщику. Можно установить задание, запустить сборщик разово или отменить действие без изменения настроек.

## v1.1.20.22

> [v1.1.20.22](https://github.com/Weegley/QuotaDesktop/releases/tag/v1.1.20.22)

### What's new

- Install the optional Task Scheduler task from general settings or **Data Usage → Monitoring → Applications**. After confirmation, Quota Desktop can start its traffic collector without a UAC prompt on each launch.
- The portable EXE includes the collector. You can disable, enable, update or remove the task and collector from settings. After an app update, Quota Desktop offers to replace the collector only if it changed.

### Что нового

- В общих настройках и в разделе **Расход → Мониторинг → Приложения** можно установить задание планировщика Windows. После подтверждения сборщик трафика запускается без запроса UAC при каждом старте программы.
- Сборщик встроен в единый EXE. В настройках можно отключить и включить задание, обновить сборщик или удалить его вместе с заданием. После обновления программы замена сборщика предлагается только при изменении его содержимого.

## v1.0.19.21

> [v1.0.19.21](https://github.com/Weegley/QuotaDesktop/releases/tag/v1.0.19.21)

### What's new

- Open **Data Usage → Monitoring** for an hourly chart, per-app traffic estimates, minute peaks and exclusions by executable, IP or subnet. Compare this PC with the shared Dualog quota.
- Profiles can automatically restore a Windows metered connection and save its original setting. Both new features are off by default.
- Notifications distinguish failed Dualog session checks from confirmed disconnections.

### Что нового

- В разделе **Расход → Мониторинг** появились почасовой график, оценка расхода по приложениям, минутные пики и исключения по имени программы, IP или подсети. Расход ПК можно сравнить со списаниями Dualog.
- Для сетевого профиля можно включить автоматическое восстановление лимитного подключения Windows и вернуть исходный режим. Обе новые функции по умолчанию выключены.
- Уведомления различают сбой проверки сессии Dualog и подтверждённое отключение.

## v1.0.18.20

> [v1.0.18.20](https://github.com/Weegley/QuotaDesktop/releases/tag/v1.0.18.20)

### What's new

- After WinHTTP error 12030, Quota Desktop retries a GET request once if the network route still matches. Temporary connection errors can now be handled without signing in again. POST requests are never replayed by the app.
- If a network error prevents session verification, the app waits for the next check before reporting a lost connection. DEBUG logs show the failure stage and retry result.
- Each profile now has a **Disable HTTP Keep-Alive** option under **Network**. It is off by default and can be changed without signing out or disabling session renewal.

### Что нового

- При ошибке WinHTTP 12030 Quota Desktop один раз повторяет GET, если сетевой маршрут не изменился. При временных сбоях программа сохраняет авторизацию. POST-запросы программа не повторяет.
- Если из-за сетевой ошибки не удалось проверить сессию, программа ждёт следующей проверки перед уведомлением о потере связи. В DEBUG видны этап сбоя и результат повторного запроса.
- На вкладке «Сеть» каждого профиля появилась настройка «Отключить HTTP Keep-Alive». По умолчанию она выключена. Менять её можно без выхода из аккаунта и отключения продления сессии.

## v1.0.18.19

> [v1.0.18.19](https://github.com/Weegley/QuotaDesktop/releases/tag/v1.0.18.19)

### What's new

- The tray menu and double-click now restore the window even if Windows hid it at launch.
- DEBUG logs explain why saved traffic readings were accepted or rejected, with separate results for account usage and adapter counters.

### Что нового

- Окно снова открывается из меню трея и по двойному щелчку, даже если Windows скрыла его при запуске.
- В DEBUG видны причины принятия или отклонения сохранённых показаний отдельно для расхода аккаунта и счётчиков адаптера.

## v1.0.18.18

> [v1.0.18.18](https://github.com/Weegley/QuotaDesktop/releases/tag/v1.0.18.18)

### What's new

- Changing the server address keeps the saved password for the same login. Confirm the new address before signing in.
- After sleep, the app counts local traffic when it can verify that the adapter counters are continuous.
- If another application locks the traffic CSV, Quota Desktop queues readings and retries writing them in order.
- Traffic logs now recover account usage across a Windows restart even when Wi-Fi reconnects late or adapter counters reset. The difference stays blank when the local interval is incomplete.

### Что нового

- При смене адреса сервера пароль сохраняется, если логин остался прежним. Перед входом нужно подтвердить новый адрес.
- После сна программа учитывает расход ПК, если удалось подтвердить непрерывность счётчиков адаптера.
- Если другая программа заблокировала CSV, Quota Desktop ставит замеры в очередь и повторяет запись по порядку.
- Журнал восстанавливает расход аккаунта после перезагрузки Windows, даже если Wi-Fi подключился с задержкой или счётчики адаптера сбросились. При неполных данных о расходе ПК разница остаётся пустой.

## v1.0.18.17

> [v1.0.18.17](https://github.com/Weegley/QuotaDesktop/releases/tag/v1.0.18.17)

### What's new

- Traffic logging now includes the interval across a normal restart or update when the same session and counters can be verified. This works from the second launch of a version that saves readings.

### Что нового

- Журнал расхода учитывает промежуток между штатным выходом и следующим запуском, в том числе при обновлении. Для этого программа проверяет сессию и непрерывность счётчиков. Функция работает со второго запуска версии, которая сохраняет показания.

## v1.0.18.16

> [v1.0.18.16](https://github.com/Weegley/QuotaDesktop/releases/tag/v1.0.18.16)

### What's new

- After a gap in quota readings, the traffic log now compares account and adapter usage over the full interval. Each adapter byte is counted once.

### Что нового

- Если свежая квота пришла с задержкой, журнал теперь показывает расход аккаунта и разницу с трафиком адаптера за весь промежуток. Расход адаптера учитывается один раз.

## v1.0.18.15

> [v1.0.18.15](https://github.com/Weegley/QuotaDesktop/releases/tag/v1.0.18.15)

### What's new

- Data Usage now opens on the active provider every time. Click a provider in the upper table to see its daily usage. Refreshing the data keeps your selection until you leave the tab.

### Что нового

- При каждом открытии вкладки «Расход» выделяется текущий провайдер. Чтобы посмотреть расход другого провайдера по дням, нажмите на его строку в верхней таблице. При обновлении данных выбор сохраняется до ухода с вкладки.

## v1.0.18.14

> [v1.0.18.14](https://github.com/Weegley/QuotaDesktop/releases/tag/v1.0.18.14)

### What's new

- New application and traffic logs are saved alongside settings in %LOCALAPPDATA%\QuotaDesktop so temporary file cleanup does not erase them. Earlier logs remain in %TEMP%\QuotaDesktop.

### Что нового

- Теперь журнал программы и CSV-файлы расхода трафика сохраняются рядом с настройками в %LOCALAPPDATA%\QuotaDesktop. Очистка временной папки их не затронет. Старые журналы остаются в %TEMP%\QuotaDesktop.

## v1.0.18.13

> [v1.0.18.13](https://github.com/Weegley/QuotaDesktop/releases/tag/v1.0.18.13)

### What's new

- Optional daily traffic logs compare the account quota with the physical adapter's byte counters. Open the log folder from General settings. CSV files cover up to 31 UTC days.
- Optional alerts report newly connected devices using existing server polls. Manage each account's IP whitelist and descriptions in General settings or My Devices. The log includes all devices.
- My Devices shows available NetBIOS names in place of the generic Device label. Traffic logging also resolves names in the tray and records them in a separate CSV column.
- Both options are off by default and can be changed without restarting.

### Что нового

- Добавлен отдельный журнал расхода трафика. В нём можно сравнить расход квоты аккаунта со счётчиками физического адаптера. Папка открывается из общих настроек. CSV-файлы хранятся до 31 суток по UTC.
- Добавлены уведомления о новых устройствах по результатам штатного опроса. Белый список IP и описания устройств задаются для каждого аккаунта в общих настройках или на вкладке «Устройства». В журнал попадают все устройства.
- На вкладке «Устройства» доступные имена NetBIOS заменяют стандартную подпись «Устройство». При включённом журналировании имена определяются и в трее и сохраняются в отдельном столбце CSV.
- Обе функции по умолчанию выключены и применяются без перезапуска.

## v1.0.17.12

> [v1.0.17.12](https://github.com/Weegley/QuotaDesktop/releases/tag/v1.0.17.12)

### What's new

- When the quota runs out, the app checks it every five minutes or sooner if the server reports an earlier reset. Wallet protection stays active.
- A successful check clears the network failure counter. The next outage starts with a five-second retry.
- Log entries now include the local date and time. Browse the last 24 hours of the current run in pages of 1,000 entries. Copy and Save include all entries matching the filter.
- Optional file logging now keeps up to three daily files in the temporary folder.

### Что нового

- При исчерпании квоты приложение проверяет её каждые пять минут или раньше, если сервер сообщил о более скором начале нового периода. Защита кошелька продолжает работать.
- Успешная проверка сбрасывает счётчик сетевых ошибок. При следующем сбое первая повторная попытка выполняется через пять секунд.
- В журнале появились местная дата и время. За текущий запуск доступны последние 24 часа по 1 000 записей на странице. Копирование и сохранение включают все записи по выбранному фильтру.
- Если включена запись журнала во временную папку, там хранится до трёх суточных файлов.

## v1.0.17.11

> [v1.0.17.11](https://github.com/Weegley/QuotaDesktop/releases/tag/v1.0.17.11)

### What's new

- Fixed automatic reconnection when a session expires during sleep or Modern Standby, even if Wi-Fi is already back and the IP address is unchanged.
- After wake, Quota Desktop checks the network, session and quota again. The DEBUG log now shows when the PC wakes and why the app reconnects.

### Что нового

- Исправлено автоматическое переподключение, если сессия истекла во время сна или в режиме Modern Standby. Оно теперь работает, даже если Wi-Fi уже восстановился и IP-адрес не изменился.
- После пробуждения Quota Desktop заново проверяет сеть, сессию и квоту. В журнале DEBUG теперь видны момент пробуждения и причина переподключения.

## v1.0.17.10

> [v1.0.17.10](https://github.com/Weegley/QuotaDesktop/releases/tag/v1.0.17.10)

### What's new

- Quota and session renewal now follow verified provider changes, including switches between Starlink and VSAT. The log records channel changes.
- When the remaining quota is unknown, you can confirm a manual update download. Downloads stay blocked at the quota limit.
- Select DEBUG in the log to see request timings, HTTP status codes and the reasons for quota and renewal decisions.

### Что нового

- При смене провайдера, в том числе при переходах между Starlink и VSAT, программа проверяет квоту нового канала и пересчитывает время до продления сессии. Смена канала видна в журнале.
- Если остаток квоты неизвестен, скачивание обновления можно подтвердить вручную. При достижении лимита загрузка по-прежнему заблокирована.
- Фильтр DEBUG в журнале показывает длительность запросов, коды ответов HTTP и причины, по которым программа принимает или отклоняет данные о квоте и продлевает сессию.

## v1.0.17.9

> [v1.0.17.9](https://github.com/Weegley/QuotaDesktop/releases/tag/v1.0.17.9)

### What's new

- Tooltips on the quota bar in both window modes and on the tray icon now show data amounts to two decimal places.

### Что нового

- В подсказках над полосой квоты в обоих режимах окна и над значком в трее объём трафика теперь отображается с двумя знаками после запятой.

## v1.0.17.8

> [v1.0.17.8](https://github.com/Weegley/QuotaDesktop/releases/tag/v1.0.17.8)

### What's new

- Open the ? menu in the title bar or press F1 for About, update checks, the project website, GitHub, documentation and release history.
- About now shows the version, app description and author. Licenses open in a separate window.

### Что нового

- Нажмите «?» в заголовке или F1, чтобы открыть сведения о программе, проверить обновления, перейти на сайт, GitHub, к документации или истории выпусков.
- В окне «О программе» теперь видны версия, краткое описание и автор. Лицензии открываются в отдельном окне.

## v1.0.16.7

> [v1.0.16.7](https://github.com/Weegley/QuotaDesktop/releases/tag/v1.0.16.7)

### What's new

- The profile and server channel now use the full header width. The On top checkbox and mode button sit higher on the right in both compact and full views.

### Что нового

- Строка профиля и канала сервера теперь занимает всю ширину шапки. В обоих режимах флажок «Поверх» и кнопка переключения вида остались справа и поднялись выше.

## v1.0.15.6

> [v1.0.15.6](https://github.com/Weegley/QuotaDesktop/releases/tag/v1.0.15.6)

### What's new

- Login and Logout buttons now reflect whether you are signed in, independently of the internet connection.
- Signing out pauses Auto login until the app restarts. Rejected credentials still require manual sign-in.
- A temporary network failure during sign-in no longer disables future Auto login with verified credentials. Automatic profile selection retries when the network appears and skips profiles without usable saved credentials.
- Disconnect pauses automatic connections until you reconnect in the app or browser on this PC or restart the app. The Auto connect setting stays unchanged.
- Keep session alive renews an active session independently of Auto connect.

### Что нового

- Кнопки «Войти» и «Выйти» теперь учитывают состояние входа в аккаунт независимо от подключения к интернету.
- После выхода из аккаунта автовход снова работает при перезапуске, если пароль сохранён. После отказа сервера по-прежнему нужен ручной вход.
- Временный сбой сети при входе с проверенными данными больше не блокирует автовход при запуске. Автовыбор профиля повторяется при появлении сети и пропускает профили без сохранённых данных для входа.
- После ручного отключения автоподключение приостанавливается до нового подключения на этом ПК через приложение или браузер либо до перезапуска программы. Настройка профиля сохраняется.
- «Поддерживать сессию» продлевает активную сессию независимо от автоподключения.

## v1.0.14.5

> [v1.0.14.5](https://github.com/Weegley/QuotaDesktop/releases/tag/v1.0.14.5)

### What's new

- The update window lists each stable build since the installed version in the selected language, newest first.
- Check now in General settings opens release notes when an update is available. Choosing Later keeps settings open and saves the check result.
- After an update, the app reopens the previous tab and, when applicable, General settings.
- An available version stays visible with an Update button, even after restarting the app.
- Choose “Don't show again” to keep scheduled checks without automatic pop-ups. Use Update to open the offer manually.

### Что нового

- В окне обновления видны все стабильные сборки после установленной версии на выбранном языке, начиная с самой новой.
- Если найдена новая версия, «Проверить сейчас» открывает описание обновления. После выбора «Позже» настройки остаются открытыми, результат проверки сохраняется.
- После обновления программа восстанавливает вкладку и, если обновление запущено из общих настроек, открывает их снова.
- Если доступна новая версия, панель с её номером и кнопкой «Обновить» остаётся видимой и после перезапуска.
- Флажок «Не показывать снова» оставляет проверки по расписанию без всплывающих окон. Кнопка «Обновить» открывает описание выпуска.

## v1.0.13.3

> [v1.0.13.3](https://github.com/Weegley/QuotaDesktop/releases/tag/v1.0.13.3)

### What's new

- The update window shows download progress, transferred bytes and the verification stage.
- Fixed update startup when the executable or temporary folder is reached through a Windows directory junction.
- Update errors identify the step that failed and include the Windows error code when available.
- Compact mode labels the renewal countdown in the selected language.
- The update window now shows changes since your installed build, including skipped releases, without repeating the same items.
- If GitHub cannot return the full history, you can still review the latest release and download the verified update.

### Что нового

- В окне обновления видны процент загрузки, скачанный объём и этап проверки архива.
- Исправлен запуск обновления при доступе к программе или временной папке через точку соединения Windows.
- При ошибке обновления виден этап сбоя и, если доступен, код ошибки Windows.
- В компактном режиме подпись таймера продления отображается на выбранном языке.
- Окно обновления показывает изменения с установленной сборки, включая пропущенные релизы. Повторяющиеся пункты выводятся один раз.
- Если GitHub не вернул всю историю, можно прочитать описание последнего релиза и скачать проверенное обновление.

## v1.0.12.2

> [v1.0.12.2](https://github.com/Weegley/QuotaDesktop/releases/tag/v1.0.12.2)

### What's new

- First GitHub release of Quota Desktop for Windows x64. Extract the single portable executable, Quota Desktop.exe.
- The window title includes the version. The built-in updater checks stable releases on GitHub.
- Users of builds before 1.0.12 should extract this version manually once because the executable was renamed.

### Что нового

- Первый релиз Quota Desktop для Windows x64 на GitHub. В архиве один переносимый файл Quota Desktop.exe.
- Номер версии добавлен в заголовок окна. Программа проверяет стабильные релизы на GitHub.
- При переходе с версий до 1.0.12 один раз распакуйте новый файл вручную из-за переименования EXE.

## v1.0.11

### What's new

- Refresh Data Usage when opened, including after a pending request. Select the active channel by default and distinguish missing daily entries from loading errors.
- Configure session timing, quota protection and low quota alerts separately for each profile.
- Label the server version and clarify the server channel heading.

### Что нового

- «Расход» обновляется при открытии, даже если в этот момент выполнялся другой запрос. По умолчанию выбран текущий канал. Для пустой истории и ошибок загрузки предусмотрены разные сообщения.
- Вкладка «Сессия» перенесена в настройки профиля вместе с интервалами, резервом и порогом предупреждения.
- В шапке добавлено двоеточие после «Канал сервера». Версия сервера подписана в строке с IP-адресами.

## v1.0.10

### What's new

- Give the provider summary more space on the Data Usage tab while keeping daily history visible.

### Что нового

- На вкладке «Расход» увеличена таблица каналов и уменьшена таблица расхода по дням.

## v1.0.9

### What's new

- The full window now fits the tallest tab at the current display scale. Compact mode is unchanged.

### Что нового

- Высота полного окна подстраивается под самую высокую вкладку с учётом масштаба Windows. Компактный режим не изменился.

## v1.0.8

### What's new

- Resume Wi-Fi maintenance when the selected adapter rejoins the chosen network.
- Configure auto login, auto connect, session renewal and reconnection separately under Edit profile → Automation.

### Что нового

- Поддержание Wi-Fi возобновляется после возвращения выбранного адаптера в нужную сеть.
- Автовход, автоподключение, поддержание сессии и восстановление связи перенесены в «Изменить профиль → Автоматика». У каждого профиля свои значения.

## v1.0.7

### What's new

- Remember unfinished sign-in details across restarts when requested. Require manual sign-in before using them automatically.
- Check Wi-Fi and reconnect through saved Windows profiles without requesting location access. Distinguish an unknown SSID from a different network.

### Что нового

- «Сохранить данные входа» работает ещё до первого входа. Автовход с новыми данными возможен после успешного ручного входа.
- Для проверки Wi-Fi и восстановления связи по сохранённому профилю Windows геолокация не требуется. Отдельные сообщения поясняют, когда сеть не совпадает и когда её имя неизвестно.

## v1.0.6

### What's new

- Keep unfinished sign-in fields separate for each profile when switching profiles or changing the language. Drafts stay in memory until exit.

### Что нового

- При смене профиля или языка незавершённый ввод сохраняется отдельно для каждого профиля до закрытия приложения.

## v1.0.5

### What's new

- Bind Dualog requests to a physical adapter and prefer verified Ethernet profiles over Wi-Fi.
- Edit, rename and copy profiles. Network settings stay with each profile. Session and notification preferences apply to all profiles.
- Keep the same window center in both fixed-size modes. Minimize to tray is on by default and close to tray is off.

### Что нового

- Запросы Dualog идут через выбранный адаптер. При автоматическом выборе профиля приоритет у проверенного подключения LAN.
- Профили можно изменить, переименовать и скопировать. У каждого своя сеть. Параметры сессии и уведомлений общие.
- Полный и компактный режимы сохраняют общий центр окна. По умолчанию сворачивание скрывает окно в трее, а крестик завершает программу.

## v1.0.4

### What's new

- List only physical network adapters, excluding virtual interfaces and duplicate Wi-Fi ports.

### Что нового

- В списке сетевых адаптеров остались только физические устройства. Виртуальные интерфейсы и дополнительные порты одной карты Wi-Fi скрыты.

## v1.0.3

### What's new

- Hide VMware and recognized VPN adapters in the network selector.
- Show days in the quota reset countdown when more than 24 hours remain.

### Что нового

- В списке сетевых адаптеров скрыты VMware и распознанные VPN.
- Если до обновления квоты больше 24 часов, таймер показывает дни, часы, минуты и секунды.

## v1.0.2

### What's new

- Network settings now list saved Wi-Fi networks automatically for the selected adapter, without scanning.
- The network tab reports unavailable profiles and preserves a previously selected network.

### Что нового

- При выборе адаптера автоматически загружаются сохранённые сети Wi-Fi без сканирования эфира.
- Вкладка сети показывает ошибки чтения профилей и сохраняет ранее выбранную сеть, даже если она временно недоступна.

## v1.0.1

### What's new

- Test a server without Wi-Fi location access or account credentials.
- Check session identity before manual commands and wait for a verified quota reset.
- Keep monitoring the connection during update checks and downloads.

### Что нового

- Для проверки сервера больше не нужны геолокация и данные аккаунта.
- Перед ручными командами приложение сверяет сессию, а после исчерпания квоты ждёт подтверждения нового периода.
- Контроль подключения продолжается во время проверки и загрузки обновлений.

## v1.0.0

### What's new

- First portable Windows release of Quota Desktop.
- Manage your own Dualog session, check quota and usage, and renew automatically.
- Save profiles, use the compact window and monitor status from the system tray.

### Что нового

- Первая переносимая версия Quota Desktop для Windows.
- Управление своей сессией Dualog, просмотр квоты и расхода, автоматическое продление.
- Сохранение профилей, компактное окно и состояние подключения в системном трее.
