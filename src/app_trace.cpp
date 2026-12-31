#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#include <winsvc.h>
#include <evntrace.h>
#include <evntcons.h>
#include <iphlpapi.h>
#include <objbase.h>
#include <shellapi.h>

#include "app_trace.h"
#include "hotspot.h"
#include "collector_task.h"
#include <algorithm>
#include <atomic>
#include <compare>
#include <cstring>
#include <map>
#include <mutex>
#include <optional>
#include <thread>
#include <utility>

namespace quota {
namespace app_trace_detail {
namespace {
constexpr Address mapped{0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 255, 255};

Address address(const void* data, bool v6) {
    Address result = v6 ? Address{} : mapped;
    std::memcpy(result.data() + (v6 ? 0 : 12), data, v6 ? 16 : 4);
    return result;
}
} // namespace

Services dedicatedServices() {
    SC_HANDLE manager = OpenSCManagerW(nullptr, nullptr, SC_MANAGER_ENUMERATE_SERVICE);
    if (!manager)
        return {};
    std::unique_ptr<std::remove_pointer_t<SC_HANDLE>, decltype(&CloseServiceHandle)> guard(manager,
                                                                                           CloseServiceHandle);
    // A partial enumeration isn't sufficient to tell whether a PID is shared.
    constexpr DWORD capacity = 256 * 1024;
    auto buffer = std::make_unique_for_overwrite<BYTE[]>(capacity);
    DWORD needed = 0, count = 0;
    if (!EnumServicesStatusExW(manager, SC_ENUM_PROCESS_INFO, SERVICE_WIN32, SERVICE_ACTIVE, buffer.get(),
                               capacity, &needed, &count, nullptr, nullptr))
        return {};
    const auto* records = reinterpret_cast<const ENUM_SERVICE_STATUS_PROCESSW*>(buffer.get());
    Services result;
    for (DWORD i = 0; i < count; ++i) {
        const auto& entry = records[i];
        const auto& status = entry.ServiceStatusProcess;
        if (!status.dwProcessId)
            continue;
        auto [it, unique] = result.try_emplace(status.dwProcessId);
        // Windows can report both service bits (0x30) for a split svchost.
        if (!unique || status.dwCurrentState != SERVICE_RUNNING ||
            !(status.dwServiceType & SERVICE_WIN32_OWN_PROCESS) || !entry.lpServiceName) {
            it->second.clear();
            continue;
        }
        char utf8[1024];
        int n = WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, entry.lpServiceName, -1, utf8, sizeof(utf8),
                                    nullptr, nullptr);
        if (n > 1 && n - 1 <= 1024 - 13)
            it->second.assign(utf8, n - 1);
    }
    std::erase_if(result, [](const auto& item) { return item.second.empty(); });
    return result;
}

static std::int64_t eventSecond(std::uint64_t fileTime) {
    constexpr std::uint64_t epoch = 116444736000000000ULL;
    return fileTime < epoch ? 0 : std::int64_t((fileTime - epoch) / 10000000ULL);
}
std::int64_t eventMinute(std::uint64_t fileTime) {
    return eventSecond(fileTime) / 60 * 60;
}

Result decode(unsigned id, unsigned version, std::span<const std::uint8_t> data, Packet& out) {
    // The v0 manifest puts PID, size, daddr, saddr before ports, sequence and
    // connection fields. EventHeader.ProcessId may be a kernel worker instead.
    bool v6 = false;
    switch (id) {
    case 10:
    case 11:
    case 42:
    case 43:
        break;
    case 26:
    case 27:
    case 58:
    case 59:
        v6 = true;
        break;
    default:
        return Result::Ignored; // Exclude connection management and TCP retransmits.
    }
    if (version != 0 || data.size() < (v6 ? 40u : 16u))
        return Result::Invalid;
    std::memcpy(&out.pid, data.data(), 4);
    std::memcpy(&out.bytes, data.data() + 4, 4);
    out.destination = address(data.data() + 8, v6);
    out.source = address(data.data() + (v6 ? 24 : 12), v6);
    out.received = (id & 1) != 0;
    return out.bytes ? Result::Data : Result::Ignored;
}

bool selectEndpoints(Packet& packet, std::span<const Address> selected, std::span<const Address> other) {
    auto contains = [](auto range, const Address& ip) {
        return std::find(range.begin(), range.end(), ip) != range.end();
    };
    // TCP receives can use socket order, UDP receives packet order. Normalize
    // to local, remote. Reject host-local traffic and ambiguous interface matches.
    bool source = contains(selected, packet.source), dest = contains(selected, packet.destination);
    if (source == dest || (dest && !packet.received) || contains(other, packet.source) ||
        contains(other, packet.destination))
        return false;
    if (dest)
        std::swap(packet.source, packet.destination);
    return true;
}
} // namespace app_trace_detail

namespace {
using namespace app_trace_detail;
constexpr GUID networkProvider{0x7dd42a49, 0x5329, 0x4832, {0x8d, 0xfd, 0x43, 0xd9, 0x79, 0x15, 0x3a, 0x88}};
constexpr std::size_t maxFlows = 4096;

struct Handle {
    HANDLE value = nullptr;
    explicit Handle(HANDLE h = nullptr) : value(h) {}
    Handle(const Handle&) = delete;
    Handle& operator=(const Handle&) = delete;
    ~Handle() { reset(); }
    explicit operator bool() const { return value && value != INVALID_HANDLE_VALUE; }
    void reset(HANDLE h = nullptr) {
        if (*this)
            CloseHandle(value);
        value = h;
    }
};

std::wstring guidText(const GUID& id) {
    wchar_t text[39]{};
    StringFromGUID2(id, text, 39);
    return text;
}

bool validGuid(std::wstring_view text, GUID& id) {
    return text.size() == 38 && text.front() == L'{' && text.back() == L'}' &&
           SUCCEEDED(CLSIDFromString(std::wstring(text).c_str(), &id)) && guidText(id) == text;
}

std::wstring pipeName(std::wstring_view token) {
    return LR"(\\.\pipe\QuotaDesktop.AppTrace.)" + std::wstring(token);
}

DWORD createChannel(Handle& pipe, const std::wstring& nonce, bool manualElevation) {
    // The default pipe DACL grants read access more broadly. Restrict both
    // endpoints to this user. Only an explicit runas may use a different admin.
    Handle token;
    alignas(TOKEN_USER) BYTE user[sizeof(TOKEN_USER) + SECURITY_MAX_SID_SIZE]{};
    DWORD size = sizeof(user);
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &token.value) ||
        !GetTokenInformation(token.value, TokenUser, user, size, &size))
        return GetLastError();
    alignas(ACL) BYTE storage[sizeof(ACL) + 2 * (sizeof(ACCESS_ALLOWED_ACE) + SECURITY_MAX_SID_SIZE)]{};
    auto acl = reinterpret_cast<ACL*>(storage);
    if (!InitializeAcl(acl, sizeof(storage), ACL_REVISION) ||
        !AddAccessAllowedAce(acl, ACL_REVISION, GENERIC_ALL, reinterpret_cast<TOKEN_USER*>(user)->User.Sid))
        return GetLastError();
    if (manualElevation) {
        alignas(SID) BYTE admins[SECURITY_MAX_SID_SIZE]{};
        size = sizeof(admins);
        if (!CreateWellKnownSid(WinBuiltinAdministratorsSid, nullptr, admins, &size) ||
            !AddAccessAllowedAce(acl, ACL_REVISION, GENERIC_ALL, admins))
            return GetLastError();
    }
    SECURITY_DESCRIPTOR descriptor{};
    if (!InitializeSecurityDescriptor(&descriptor, SECURITY_DESCRIPTOR_REVISION) ||
        !SetSecurityDescriptorDacl(&descriptor, TRUE, acl, FALSE) ||
        !SetSecurityDescriptorControl(&descriptor, SE_DACL_PROTECTED, SE_DACL_PROTECTED))
        return GetLastError();
    SECURITY_ATTRIBUTES attributes{sizeof(attributes), &descriptor, FALSE};
    pipe.reset(
        CreateNamedPipeW(pipeName(nonce).c_str(), PIPE_ACCESS_DUPLEX | FILE_FLAG_FIRST_PIPE_INSTANCE,
                         PIPE_TYPE_MESSAGE | PIPE_READMODE_MESSAGE | PIPE_NOWAIT | PIPE_REJECT_REMOTE_CLIENTS, 1,
                         64, 1024 * 1024, 0, &attributes));
    return pipe ? ERROR_SUCCESS : GetLastError();
}

std::wstring imagePath(HANDLE process) {
    std::wstring path(32768, L'\0');
    DWORD size = DWORD(path.size());
    if (!QueryFullProcessImageNameW(process, 0, path.data(), &size))
        return {};
    path.resize(size);
    return path;
}

struct Process {
    std::uint64_t created = 0;
    std::string name;
    bool serviceHost = false;
};

Process lookup(DWORD pid) {
    if (pid == 4)
        return {0, "System"};
    Handle process(OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid));
    FILETIME created{}, exit{}, kernel{}, user{};
    if (!process || !GetProcessTimes(process.value, &created, &exit, &kernel, &user))
        return {};
    auto path = imagePath(process.value);
    auto start = path.find_last_of(L'\\');
    if (start == std::wstring::npos)
        return {};
    auto name = path.substr(start + 1);
    char utf8[1024];
    int size = WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, name.data(), int(name.size()), utf8,
                                   sizeof(utf8), nullptr, nullptr);
    bool serviceHost = false;
    if (_wcsicmp(name.c_str(), L"svchost.exe") == 0) {
        wchar_t system[MAX_PATH]{};
        auto length = GetSystemDirectoryW(system, MAX_PATH);
        serviceHost = length && length < MAX_PATH &&
                      _wcsicmp(path.c_str(), (std::wstring(system) + L"\\svchost.exe").c_str()) == 0;
    }
    return {(std::uint64_t(created.dwHighDateTime) << 32) | created.dwLowDateTime, std::string(utf8, size),
            serviceHost};
}

std::string ipText(const Address& ip) {
    char text[INET6_ADDRSTRLEN]{};
    bool v4 = std::equal(mapped.begin(), mapped.begin() + 12, ip.begin());
    InetNtopA(v4 ? AF_INET : AF_INET6, ip.data() + (v4 ? 12 : 0), text, sizeof(text));
    return text;
}

// One message per aggregated flow, with a variable-length UTF-8 basename.
// A header alone with no bytes signals readiness or reports loss.
struct Message {
    std::uint64_t received{}, sent{}, lost{}, lostBuffers{};
    Address local{}, remote{};
    // Retain the pipe layout. Positive stamps are legacy UTC minutes, negative stamps
    // encode precise UTC seconds. Older readers fall back to their current minute.
    std::int64_t stamp{};
    std::uint8_t waiting{};
    char app[1024]{};
};
constexpr DWORD headerSize = offsetof(Message, app);

struct Key {
    DWORD pid;
    Address local, remote;
    std::int64_t secondUtc;
    auto operator<=>(const Key&) const = default;
};
struct Counter {
    std::uint64_t received{}, sent{}, events{}, first{};
};

struct Consumer {
    std::mutex mutex;
    std::vector<Address> selected, other;
    std::map<Key, Counter> counts;
    std::uint64_t dropped = 0;

    // Only the controller reads online. Leave the last active addresses intact
    // until ProcessTrace has drained its final buffers after disconnection.
    bool online = false;
    DWORD refresh(const GUID& id) {
        online = false;
        MIB_IF_ROW2 iface{};
        auto error = ConvertInterfaceGuidToLuid(&id, &iface.InterfaceLuid);
        if (!error)
            error = GetIfEntry2(&iface);
        if (error == ERROR_FILE_NOT_FOUND || error == ERROR_NOT_FOUND)
            return ERROR_SUCCESS;
        if (error)
            return error;
        if (iface.InterfaceGuid != id || iface.OperStatus != IfOperStatusUp)
            return ERROR_SUCCESS;
        PMIB_UNICASTIPADDRESS_TABLE table = nullptr;
        if ((error = GetUnicastIpAddressTable(AF_UNSPEC, &table)) != NO_ERROR)
            return error;
        std::unique_ptr<MIB_UNICASTIPADDRESS_TABLE, decltype(&FreeMibTable)> guard(table, FreeMibTable);
        std::vector<Address> current, rest;
        for (ULONG i = 0; i < table->NumEntries; ++i) {
            auto& row = table->Table[i];
            auto& list = row.InterfaceLuid.Value == iface.InterfaceLuid.Value ? current : rest;
            if (row.Address.si_family == AF_INET)
                list.push_back(address(&row.Address.Ipv4.sin_addr, false));
            else if (row.Address.si_family == AF_INET6)
                list.push_back(address(&row.Address.Ipv6.sin6_addr, true));
        }
        std::lock_guard lock(mutex);
        if (current.empty())
            return ERROR_SUCCESS;
        online = true;
        selected.swap(current);
        other.swap(rest);
        return ERROR_SUCCESS;
    }

    static void WINAPI event(EVENT_RECORD* record) noexcept {
        auto& header = record->EventHeader;
        if (header.ProviderId != networkProvider)
            return;
        auto& self = *static_cast<Consumer*>(record->UserContext);
        auto& desc = header.EventDescriptor;
        Packet packet;
        auto result = decode(desc.Id, desc.Version,
                             {static_cast<const BYTE*>(record->UserData), record->UserDataLength}, packet);
        if (result == Result::Ignored)
            return;
        std::lock_guard lock(self.mutex);
        if (result == Result::Invalid) {
            ++self.dropped;
            return;
        }
        if (!selectEndpoints(packet, self.selected, self.other))
            return;
        try {
            auto time = std::uint64_t(header.TimeStamp.QuadPart);
            Key key{packet.pid, packet.source, packet.destination, eventSecond(time)};
            if (self.counts.size() >= maxFlows && !self.counts.contains(key)) {
                ++self.dropped;
                return;
            }
            auto& total = self.counts[key];
            (packet.received ? total.received : total.sent) += packet.bytes;

            if (!total.events++ || total.first > time)
                total.first = time;
        } catch (...) {
            ++self.dropped;
        }
    }
};

struct Reporter {
    HANDLE pipe;
    bool identifyServices;
    ULONG previousLost = 0, previousBuffers = 0;
    std::uint64_t lost = 0, buffers = 0;

    bool send(Message& message, DWORD length, std::uint64_t events) {
        message.lost = lost;
        message.lostBuffers = buffers;
        DWORD written = 0;
        if (!WriteFile(pipe, &message, headerSize + length, &written, nullptr))
            return false;
        // PIPE_NOWAIT message writes are atomic. If the UI is busy and the
        // pipe is full, carry the loss forward without stalling ProcessTrace.
        if (!written) {
            lost += events;
            return true;
        }
        lost = buffers = 0;
        return written == headerSize + length;
    }

    bool hotspot(HotspotCapture& capture) {
        ULONG error{};
        auto rows = capture.drain(error);
        if (error)
            ++buffers;
        for (const auto& [stamp, bytes] : rows) {
            auto emit = [&](const char* key, uint64_t rx, uint64_t tx) {
                if (!rx && !tx)
                    return true;
                Message message{rx, tx, 0, 0, {}, {}, -stamp};
                auto size = DWORD(std::strlen(key));
                std::memcpy(message.app, key, size);
                return send(message, size, 1);
            };
            if (!emit(hotspotKey, bytes.rx, bytes.tx) ||
                !emit(hotspotLocalKey, bytes.localRx, bytes.localTx))
                return false;
        }
        return true;
    }

    bool flush(Consumer& data, const EVENT_TRACE_PROPERTIES& stats) {
        lost += ULONG(stats.EventsLost - previousLost);
        buffers += ULONG(stats.RealTimeBuffersLost - previousBuffers);
        previousLost = stats.EventsLost;
        previousBuffers = stats.RealTimeBuffersLost;
        std::map<Key, Counter> snapshot;
        {
            std::lock_guard lock(data.mutex);
            snapshot.swap(data.counts);
            lost += std::exchange(data.dropped, 0);
        }
        DWORD lastPid = 0;
        Process process;
        Services services;
        bool enumerated = false;
        for (const auto& [key, total] : snapshot) {
            if (key.pid != lastPid) {
                process = lookup(key.pid);
                if (identifyServices && process.serviceHost) {
                    if (!enumerated) {
                        services = dedicatedServices();
                        enumerated = true;
                        // Revalidate the first PID after taking the service snapshot.
                        process = lookup(key.pid);
                    }
                    if (auto found = services.find(key.pid); process.serviceHost && found != services.end())
                        process.name = "svchost.exe:" + found->second;
                }
                lastPid = key.pid;
            }
            Message message{total.received, total.sent, 0, 0, key.local, key.remote, -key.secondUtc};
            // A reused PID must never charge an earlier event to the new image.
            DWORD length = process.created <= total.first ? DWORD(process.name.size()) : 0;
            std::memcpy(message.app, process.name.data(), length);
            if (!send(message, length, total.events))
                return false;
        }
        Message status;
        return (!snapshot.empty() && !lost && !buffers) || send(status, 0, 0);
    }
};

struct Trace {
    struct Properties {
        EVENT_TRACE_PROPERTIES info{};
        wchar_t names[1024]{};
    } props;
    TRACEHANDLE session = 0, reader = INVALID_PROCESSTRACE_HANDLE;
    EVENT_TRACE_LOGFILEW source{};
    std::wstring name;
    std::thread worker;
    std::atomic<DWORD> result{ERROR_IO_PENDING};

    Handle owner;
    DWORD start(Consumer& consumer, HANDLE parent) {
        // A real-time ETW session can survive its controller. Use the client's
        // process lifetime as its identity and never stop another live reader.
        FILETIME birth{}, exit{}, kernel{}, user{};
        if (!GetProcessTimes(parent, &birth, &exit, &kernel, &user))
            return GetLastError();
        const auto stamp = (std::uint64_t(birth.dwHighDateTime) << 32) | birth.dwLowDateTime;
        name = L"QuotaDesktop.AppTrace." + std::to_wstring(GetProcessId(parent)) + L"." + std::to_wstring(stamp);
        HANDLE lock = CreateMutexW(nullptr, FALSE, name.c_str());
        const auto lockStatus = GetLastError();
        if (!lock)
            return lockStatus;
        owner.reset(lock);
        if (lockStatus == ERROR_ALREADY_EXISTS)
            return ERROR_BUSY;
        auto& info = props.info;
        info.Wnode.BufferSize = sizeof(props);
        info.Wnode.Flags = WNODE_FLAG_TRACED_GUID;
        info.Wnode.ClientContext = 2; // UTC FILETIME, also used by GetProcessTimes.
        info.LoggerNameOffset = offsetof(Properties, names);
        info.LogFileMode = EVENT_TRACE_REAL_TIME_MODE | EVENT_TRACE_NO_PER_PROCESSOR_BUFFERING;
        info.FlushTimer = 1;
        info.BufferSize = 64;
        info.MinimumBuffers = 8;
        info.MaximumBuffers = 64;
        TRACEHANDLE created = 0;
        auto status = StartTraceW(&created, name.c_str(), &info);
        if (status == ERROR_ALREADY_EXISTS) {
            Properties stale{};
            stale.info.Wnode.BufferSize = sizeof(stale);
            stale.info.LoggerNameOffset = offsetof(Properties, names);
            const auto stopped = ControlTraceW(0, name.c_str(), &stale.info, EVENT_TRACE_CONTROL_STOP);
            if (stopped && stopped != ERROR_WMI_INSTANCE_NOT_FOUND)
                return stopped;
            status = StartTraceW(&created, name.c_str(), &info);
        }
        if (status)
            return status;
        session = created;

        source.LoggerName = name.data();
        source.ProcessTraceMode = PROCESS_TRACE_MODE_REAL_TIME | PROCESS_TRACE_MODE_EVENT_RECORD;
        source.EventRecordCallback = Consumer::event;
        source.Context = &consumer;
        reader = OpenTraceW(&source);
        if (reader == INVALID_PROCESSTRACE_HANDLE)
            return GetLastError();
        if (DWORD error = EnableTraceEx2(session, &networkProvider, EVENT_CONTROL_CODE_ENABLE_PROVIDER,
                                         TRACE_LEVEL_INFORMATION, 0x30, 0, 2000, nullptr))
            return error;
        worker = std::thread([this] { result = ProcessTrace(&reader, 1, nullptr, nullptr); });
        return ERROR_SUCCESS;
    }

    DWORD stop() {
        DWORD error = ERROR_SUCCESS;
        if (session) {
            error = ControlTraceW(session, nullptr, &props.info, EVENT_TRACE_CONTROL_STOP);
            session = 0;
        }
        // A normal stop lets ProcessTrace deliver the final buffers. If the
        // session disappeared or could not be stopped, cancel the consumer.
        if (error && reader != INVALID_PROCESSTRACE_HANDLE)
            CloseTrace(reader);
        if (worker.joinable())
            worker.join();
        if (!error && reader != INVALID_PROCESSTRACE_HANDLE)
            CloseTrace(reader);
        reader = INVALID_PROCESSTRACE_HANDLE;
        return error;
    }
    ~Trace() { stop(); }
};

bool stopRequested(HANDLE parent, HANDLE pipe, DWORD timeout) {
    DWORD available = 0;
    return WaitForSingleObject(parent, timeout) != WAIT_TIMEOUT ||
           !PeekNamedPipe(pipe, nullptr, 0, nullptr, &available, nullptr) || available;
}

DWORD collect(HANDLE parent, HANDLE pipe, const GUID& adapter, bool services) {
    Consumer consumer;
    while (!stopRequested(parent, pipe, 0)) {
        if (DWORD error = consumer.refresh(adapter))
            return error;
        Reporter reporter{pipe, services};
        Message ready;
        if (!consumer.online) {
            // Do not hold a system trace session open while disconnected.
            ready.waiting = 1;
            if (!reporter.send(ready, 0, 0))
                return ERROR_BROKEN_PIPE;
            for (int i = 0; i < 10; ++i)
                if (stopRequested(parent, pipe, 100))
                    return ERROR_SUCCESS;
            continue;
        }
        Trace trace;
        if (DWORD error = trace.start(consumer, parent))
            return error;
        if (!reporter.send(ready, 0, 0))
            return ERROR_BROKEN_PIPE;
        // A mismatched scheduled client uses the legacy handshake. It would
        // treat hotspot records as ordinary processes and double count them.
        std::optional<HotspotCapture> hotspot;
        if (services)
            hotspot.emplace(adapter);
        auto next = GetTickCount64() + 1000;
        while (!stopRequested(parent, pipe, 100)) {
            auto result = trace.result.load();
            if (result != ERROR_IO_PENDING)
                return result ? result : ERROR_OPERATION_ABORTED;
            if (GetTickCount64() < next)
                continue;
            next = GetTickCount64() + 1000;
            if (DWORD error = consumer.refresh(adapter))
                return error;
            if (!consumer.online)
                break;
            if (DWORD error = ControlTraceW(trace.session, nullptr, &trace.props.info, EVENT_TRACE_CONTROL_QUERY))
                return error;
            if ((hotspot && !reporter.hotspot(*hotspot)) || !reporter.flush(consumer, trace.props.info))
                return ERROR_BROKEN_PIPE;
        }
        if (hotspot) {
            hotspot->stop();
            if (!reporter.hotspot(*hotspot))
                return ERROR_BROKEN_PIPE;
        }
        if (DWORD error = trace.stop())
            return error;
        if (!reporter.flush(consumer, trace.props.info))
            return ERROR_BROKEN_PIPE;
        if (reporter.lost || reporter.buffers)
            return ERROR_BUFFER_OVERFLOW;
        if (DWORD error = trace.result.load())
            return error;
    }
    return ERROR_SUCCESS;
}
constexpr ULONGLONG startupTimeout = 15000;
constexpr char startSignal = 's', serviceSignal = 'v';

DWORD scheduledHandshake(HANDLE parent, HANDLE pipe, bool& services) {
    // Wait for the UI to acquire a handle to the actual pipe client before
    // starting ETW. Even an immediate provider failure then has an exit code.
    auto deadline = GetTickCount64() + startupTimeout;
    while (GetTickCount64() < deadline) {
        char signal = 0;
        DWORD read = 0;
        if (ReadFile(pipe, &signal, 1, &read, nullptr)) {
            if (read != 1 || (signal != startSignal && signal != serviceSignal))
                return ERROR_INVALID_DATA;
            services = signal == serviceSignal;
            Handle token;
            TOKEN_ELEVATION elevation{};
            DWORD size = sizeof(elevation);
            if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &token.value) ||
                !GetTokenInformation(token.value, TokenElevation, &elevation, size, &size))
                return GetLastError();
            return elevation.TokenIsElevated ? ERROR_SUCCESS : ERROR_ELEVATION_REQUIRED;
        }
        if (GetLastError() != ERROR_NO_DATA || WaitForSingleObject(parent, 25) != WAIT_TIMEOUT)
            return ERROR_BROKEN_PIPE;
    }
    return ERROR_TIMEOUT;
}

int runHelper(std::wstring_view argument, bool scheduled) try {
    // <parent PID>.<random GUID>.<adapter GUID>. No paths or commands supplied by the caller.
    auto split = argument.find(L'.');
    GUID token{}, adapter{};
    if (!split || split > 10 || argument.front() == L'0' || argument.size() != split + 78 ||
        argument[split + 39] != L'.' || !validGuid(argument.substr(split + 1, 38), token) ||
        !validGuid(argument.substr(split + 40), adapter))
        return ERROR_INVALID_PARAMETER;
    std::uint64_t pid = 0;
    for (auto ch : argument.substr(0, split)) {
        if (ch < L'0' || ch > L'9')
            return ERROR_INVALID_PARAMETER;
        pid = pid * 10 + (ch - L'0');
    }
    if (!pid || pid > MAXDWORD || pid == GetCurrentProcessId())
        return ERROR_INVALID_PARAMETER;
    Handle parent(OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION | SYNCHRONIZE, FALSE, DWORD(pid)));
    auto path = imagePath(GetCurrentProcess());
    if (!parent || path.empty() ||
        (scheduled ? (path != collectorPath() || !sameCollectorUser(parent.value))
                   : imagePath(parent.value) != path))
        return ERROR_ACCESS_DENIED;
    // Never allow the lower-integrity pipe server to impersonate an elevated helper.
    Handle pipe(CreateFileW(pipeName(guidText(token)).c_str(), GENERIC_READ | GENERIC_WRITE, 0, nullptr,
                            OPEN_EXISTING, SECURITY_SQOS_PRESENT | SECURITY_ANONYMOUS, nullptr));
    ULONG server = 0;
    if (!pipe || !GetNamedPipeServerProcessId(pipe.value, &server) || server != pid ||
        WaitForSingleObject(parent.value, 0) != WAIT_TIMEOUT)
        return ERROR_ACCESS_DENIED;
    DWORD mode = PIPE_READMODE_MESSAGE | PIPE_NOWAIT;
    if (!SetNamedPipeHandleState(pipe.value, &mode, nullptr, nullptr))
        return int(GetLastError());
    bool services = !scheduled;
    if (scheduled) {
        if (DWORD error = scheduledHandshake(parent.value, pipe.value, services))
            return int(error);
    }
    return int(collect(parent.value, pipe.value, adapter, services));
} catch (...) {
    return ERROR_GEN_FAILURE;
}

} // namespace

int runAppTraceHelper(std::wstring_view argument) {
    return runHelper(argument, false);
}

int runScheduledCollector(std::wstring_view argument) {
    return runHelper(argument, true);
}

struct AppCollector::State {
    Handle pipe, process;
    ULONGLONG started = 0;
    bool connected = false;
    char handshake = startSignal;
    std::wstring scheduledPath;
    AppBatch batch;

    DWORD launch(const std::wstring& adapter, bool elevate, bool scheduled) {
        GUID id{}, token{};
        if (!validGuid(adapter, id))
            return ERROR_INVALID_PARAMETER;
        if (FAILED(CoCreateGuid(&token)))
            return ERROR_GEN_FAILURE;
        auto nonce = guidText(token);
        if (DWORD error = createChannel(pipe, nonce, elevate))
            return error;
        auto argument = std::to_wstring(GetCurrentProcessId()) + L"." + nonce + L"." + adapter;
        if (scheduled && !elevate) {
            try {
                scheduledPath = collectorPath();
                if (scheduledPath.empty())
                    return ERROR_FILE_NOT_FOUND;
                started = GetTickCount64();
                return runCollectorTask(argument);
            } catch (...) {
                return ERROR_GEN_FAILURE;
            }
        }
        auto path = imagePath(GetCurrentProcess());
        if (path.empty())
            return ERROR_FILE_NOT_FOUND;
        auto args = L"--app-trace-helper " + argument;
        if (elevate) {
            SHELLEXECUTEINFOW exec{sizeof(exec)};
            exec.fMask = SEE_MASK_NOCLOSEPROCESS | SEE_MASK_NOASYNC | SEE_MASK_FLAG_NO_UI;
            exec.lpVerb = L"runas";
            exec.lpFile = path.c_str();
            exec.lpParameters = args.c_str();
            exec.nShow = SW_HIDE;
            if (!ShellExecuteExW(&exec))
                return GetLastError();
            process.reset(exec.hProcess);
        } else {
            auto command = L"\"" + path + L"\" " + args;
            STARTUPINFOW startup{sizeof(startup)};
            PROCESS_INFORMATION info{};
            if (!CreateProcessW(path.c_str(), command.data(), nullptr, nullptr, FALSE, 0, nullptr, nullptr,
                                &startup, &info))
                return GetLastError();
            CloseHandle(info.hThread);
            process.reset(info.hProcess);
        }
        started = GetTickCount64();
        return process ? ERROR_SUCCESS : ERROR_INVALID_HANDLE;
    }

    void finish(DWORD error) {
        batch.error = error;
        batch.running = batch.waiting = false;
        pipe.reset();
        process.reset();
    }

    DWORD acceptScheduled(ULONG client) {
        // The pipe DACL restricts the caller SID. Check the session and protected
        // image here without requesting access to the higher-integrity token.
        // The elevated peer independently checks the UI token and session.
        process.reset(OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION | SYNCHRONIZE, FALSE, client));
        DWORD session = 0, ownSession = 0;
        if (!process || GetProcessId(process.value) != client || client == GetCurrentProcessId() ||
            !ProcessIdToSessionId(client, &session) || !ProcessIdToSessionId(GetCurrentProcessId(), &ownSession) ||
            session != ownSession || imagePath(process.value) != scheduledPath ||
            WaitForSingleObject(process.value, 0) != WAIT_TIMEOUT)
            return ERROR_ACCESS_DENIED;
        DWORD sent = 0;
        if (!WriteFile(pipe.value, &handshake, 1, &sent, nullptr) || sent != 1)
            return ERROR_BROKEN_PIPE;
        return ERROR_SUCCESS;
    }

    void poll(bool stopping) {
        if (!pipe)
            return;
        if (!connected) {
            ULONG client = 0;
            if (GetNamedPipeClientProcessId(pipe.value, &client) && client) {
                if (!scheduledPath.empty()) {
                    if (DWORD error = acceptScheduled(client))
                        return finish(error);
                } else if (client != GetProcessId(process.value))
                    return finish(ERROR_ACCESS_DENIED);
                connected = true;
            } else if (GetTickCount64() - started > startupTimeout)
                return finish(ERROR_TIMEOUT);
        }
        if (!process)
            return; // The scheduler has accepted the task, but no peer has connected yet.
        bool exited = WaitForSingleObject(process.value, 0) == WAIT_OBJECT_0;
        if (connected) {
            for (std::size_t i = 0; i < 4 * maxFlows; ++i) {
                Message message;
                DWORD size = 0;
                if (!ReadFile(pipe.value, &message, sizeof(message), &size, nullptr)) {
                    auto error = GetLastError();
                    if (error != ERROR_NO_DATA && error != ERROR_BROKEN_PIPE && error != ERROR_PIPE_NOT_CONNECTED)
                        return finish(error);
                    break;
                }
                if (size < headerSize || size > headerSize + sizeof(message.app))
                    return finish(ERROR_INVALID_DATA);
                batch.waiting = message.waiting != 0;
                batch.running = !batch.waiting;
                batch.lost += message.lost;
                batch.lostBuffers += message.lostBuffers;
                if (message.received || message.sent) {
                    if (message.stamp == INT64_MIN)
                        return finish(ERROR_INVALID_DATA);
                    const auto second = message.stamp < 0 ? -message.stamp : 0;
                    if (size == headerSize)
                        batch.unknown += message.received + message.sent;
                    batch.flows.push_back({std::string(message.app, size - headerSize), ipText(message.local),
                                           ipText(message.remote), message.received, message.sent,
                                           second ? second / 60 * 60 : message.stamp, second});
                }
            }
        }
        if (exited) {
            DWORD remaining = 0;
            if (connected && PeekNamedPipe(pipe.value, nullptr, 0, nullptr, &remaining, nullptr) && remaining)
                return finish(ERROR_BUFFER_OVERFLOW);
            DWORD code = 0;
            if (!GetExitCodeProcess(process.value, &code))
                return finish(GetLastError());
            batch.unexpectedExit = !stopping;
            finish(code || stopping ? code : ERROR_OPERATION_ABORTED);
        }
    }

    void stop() {
        if (!pipe)
            return;
        if (!process)
            return finish(ERROR_SUCCESS); // Cancel even before a scheduled client connects.
        poll(true);
        if (!process)
            return;
        if (!connected) {
            finish(ERROR_SUCCESS); // Prevent a pending child from opening the pipe.
            return;
        }
        DWORD sent = 0;
        WriteFile(pipe.value, "x", 1, &sent, nullptr);
        auto deadline = GetTickCount64() + 2000;
        while (process && GetTickCount64() < deadline) {
            WaitForSingleObject(process.value, 25);
            poll(true);
        }
        if (process)
            poll(true); // Include any final messages racing the deadline.
        if (process)
            finish(ERROR_TIMEOUT); // Report incomplete shutdown and independently request cleanup.
    }
};

bool CollectorRecovery::observe(std::uint64_t now, const AppBatch& batch, bool manual) {
    if (manual || batch.error == ERROR_ACCESS_DENIED || batch.error == ERROR_PRIVILEGE_NOT_HELD ||
        batch.error == ERROR_ELEVATION_REQUIRED || batch.error == ERROR_CANCELLED ||
        batch.error == ERROR_INVALID_DATA || batch.error == ERROR_INVALID_PARAMETER ||
        batch.error == ERROR_SERVICE_DISABLED) {
        *this = {};
        return false;
    }
    if (batch.running || batch.waiting) {
        if (!stable)
            stable = now;
        const bool recovered = attempts && !reported;
        reported = true;
        due = 0;
        if (now - stable >= 60000)
            attempts = 0;
        return recovered;
    }
    stable = 0;
    reported = false;
    if (batch.error && (batch.unexpectedExit || attempts) && !due && attempts < 3)
        due = now + (attempts == 0 ? 1000 : attempts == 1 ? 5000 : 30000);
    return false;
}

AppCollector::AppCollector() : state(std::make_unique<State>()) {
}
AppCollector::~AppCollector() {
    try {
        stop();
    } catch (...) {
        // Handle destruction also signals the helper if the final batch could not be allocated.
    }
}

void AppCollector::start(const std::string& adapterGuid, bool elevate, bool scheduled, bool matchingHelper) {
    stop();
    state = std::make_unique<State>();
    // Scheduled helpers can outlive a client upgrade. Keep the old payload for old peers.
    if (matchingHelper)
        state->handshake = serviceSignal;
    if (DWORD error = state->launch(std::wstring(adapterGuid.begin(), adapterGuid.end()), elevate, scheduled))
        state->finish(error);
}

void AppCollector::stop() {
    state->stop();
}

AppBatch AppCollector::drain() {
    state->poll(false);
    AppBatch result;
    result.running = state->batch.running;
    result.waiting = state->batch.waiting;
    result.error = state->batch.error;
    std::swap(result, state->batch);
    return result;
}
} // namespace quota
