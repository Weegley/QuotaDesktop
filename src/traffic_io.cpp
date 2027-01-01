#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#include <iphlpapi.h>
#include <objbase.h>

#include "traffic_io.h"
#include <nlohmann/json.hpp>
#include <algorithm>
#include <chrono>
#include <exception>
#include <memory>
#include <stdexcept>
#include <string_view>
#include <utility>

namespace quota {
namespace fs = std::filesystem;
NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE(TrafficCheckpoint, accountKey, ip, guid, resetUtc, period, session, carrier,
                                  addressCreated, utc, elapsed, quotaElapsed, sleepMs, received, sent,
                                  lastReceived, lastSent, pendingBytes, used, lastUsed, limit)
namespace {
using namespace std::chrono;

std::string utf8(const wchar_t* text) {
    char buffer[4 * (IF_MAX_STRING_SIZE + 1)];
    int n = WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, text, -1, buffer, sizeof(buffer), nullptr, nullptr);
    return n > 0 ? std::string(buffer, n - 1) : std::string{};
}

constexpr std::string_view header =
    "\xEF\xBB\xBF"
    "TimestampUTC;Event;Account;Carrier;Connected;QuotaLimitMB;QuotaUsedMB;QuotaRemainingMB;QuotaDeltaMB;"
    "QuotaUpdatedUTC;QuotaValid;AdapterName;AdapterGuid;LocalIP;ReceivedBytes;SentBytes;ReceivedDeltaBytes;"
    "SentDeltaBytes;TotalDeltaBytes;TotalDeltaMB;DifferenceMB;IntervalSeconds;DeviceCount;DeviceLimit;"
    "DeviceIPs;DeviceSessions;AddedDevices;RemovedDevices;DevicesValid;Notes;WhitelistedDevices;UnknownDevices;"
    "LocalDeviceIP;DeviceNetBIOS;DeviceMAC\r\n";
constexpr auto legacyPrefix = header.substr(0, header.find(";DeviceMAC"));
constexpr size_t columns = 1 + std::count(header.begin(), header.end(), ';');

std::string csv(const TrafficRow& row) {
    std::string line;
    for (size_t i = 0; i < row.size(); ++i) {
        if (i)
            line += ';';
        const auto& value = row[i];
        const bool quoted = value.find_first_of(";\"\r\n") != std::string::npos;
        if (quoted)
            line += '"';
        // Protect spreadsheet text cells, preserving signed decimal measurements.
        const auto first = value.find_first_not_of(" \t\r\n\v\f");
        if (first != std::string::npos && std::string_view("=+-@").find(value[first]) != std::string_view::npos &&
            !(first == 0 && value[0] == '-' && value.size() > 1 &&
              value.find_first_not_of("0123456789.", 1) == std::string::npos))
            line += '\'';
        if (!quoted) {
            line += value;
            continue;
        }
        for (char c : value) {
            if (c == '"')
                line += '"';
            line += c;
        }
        line += '"';
    }
    line += "\r\n";
    return line;
}

// Keep the day's existing schema and all previous rows intact until UTC rollover.
std::string legacyCsv(TrafficRow row) {
    if (!row.back().empty()) {
        auto& notes = row[29];
        if (!notes.empty())
            notes += ", ";
        notes += "DeviceMAC=" + row.back();
    }
    row.pop_back();
    return csv(row);
}

std::optional<sys_days> parseDay(std::wstring_view date) {
    if (date.size() != 10 || date[4] != L'-' || date[7] != L'-')
        return {};
    unsigned parts[3]{};
    for (size_t i = 0; i < date.size(); ++i) {
        if (i == 4 || i == 7)
            continue;
        if (date[i] < L'0' || date[i] > L'9')
            return {};
        auto& part = parts[i < 4 ? 0 : i < 7 ? 1 : 2];
        part = 10 * part + (date[i] - L'0');
    }
    year_month_day day{year(int(parts[0])), month(parts[1]), std::chrono::day(parts[2])};
    if (!parts[0] || !day.ok())
        return {};
    return sys_days(day);
}

void requireDirectory(const fs::path& directory) {
    auto attrs = GetFileAttributesW(directory.c_str());
    if (attrs == INVALID_FILE_ATTRIBUTES || !(attrs & FILE_ATTRIBUTE_DIRECTORY) ||
        (attrs & FILE_ATTRIBUTE_REPARSE_POINT))
        throw std::runtime_error("Unsafe traffic log directory");
}

// Inspect and act on the same handle. Never traverse a link or modify another file through a hard link.
struct LogFile {
    HANDLE handle;
    LogFile(const fs::path& path, bool append)
        : handle(CreateFileW(path.c_str(), GENERIC_READ | (append ? GENERIC_WRITE : DELETE), FILE_SHARE_READ,
                             nullptr, append ? OPEN_ALWAYS : OPEN_EXISTING, FILE_FLAG_OPEN_REPARSE_POINT,
                             nullptr)) {
        if (handle == INVALID_HANDLE_VALUE)
            throw fs::filesystem_error("Open traffic log", path,
                                       std::error_code(int(GetLastError()), std::system_category()));
    }
    ~LogFile() { CloseHandle(handle); }
    LogFile(const LogFile&) = delete;
    LogFile& operator=(const LogFile&) = delete;

    enum class Format { Invalid, Current, Legacy };
    Format format(bool allowEmpty, bool apps) const {
        BY_HANDLE_FILE_INFORMATION info{};
        if (!GetFileInformationByHandle(handle, &info))
            throw std::runtime_error("Cannot inspect traffic log");
        if (info.nNumberOfLinks != 1 ||
            (info.dwFileAttributes & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT)))
            return Format::Invalid;
        if (!info.nFileSizeLow && !info.nFileSizeHigh)
            return allowEmpty ? Format::Current : Format::Invalid;
        const auto signature = apps ? appHeader : header;
        char buffer[header.size()];
        DWORD count = 0;
        if (!ReadFile(handle, buffer, DWORD(signature.size()), &count, nullptr))
            throw std::system_error(int(GetLastError()), std::system_category(), "Read traffic log header");
        const std::string_view bytes(buffer, count);
        if (bytes == signature)
            return Format::Current;
        if (!apps && bytes.starts_with(legacyPrefix) && bytes.substr(legacyPrefix.size()).starts_with("\r\n"))
            return Format::Legacy;
        return Format::Invalid;
    }

    void append(const TrafficRow& row, bool apps) const {
        LARGE_INTEGER end{};
        const auto schema = format(true, apps);
        if (schema == Format::Invalid || !SetFilePointerEx(handle, {}, &end, FILE_END))
            throw std::runtime_error("Unexpected traffic log");
        auto line = apps ? row[1] + "\n" : schema == Format::Legacy ? legacyCsv(row) : csv(row);
        if (!end.QuadPart)
            line.insert(0, apps ? appHeader : header);
        DWORD count = 0;
        const bool ok = WriteFile(handle, line.data(), DWORD(line.size()), &count, nullptr);
        if (!ok || count != line.size()) {
            const DWORD error = ok ? ERROR_WRITE_FAULT : GetLastError();
            // A retry is safe only if the original file length was restored.
            if (SetFilePointerEx(handle, end, nullptr, FILE_BEGIN) && SetEndOfFile(handle))
                throw std::system_error(int(error), std::system_category(), "Write traffic log");
            throw std::runtime_error("Cannot write traffic log");
        }
    }
};

void cleanup(const fs::path& directory, std::optional<sys_days> keepFrom) {
    requireDirectory(directory);
    std::exception_ptr failure;
    for (const auto& item : fs::directory_iterator(directory)) {
        const auto name = item.path().filename().wstring();
        const bool apps = name.size() == 24 && name.starts_with(L"app-use-") && name.ends_with(L".jsonl");
        if (!apps && (name.size() != 22 || !name.starts_with(L"traffic-") || !name.ends_with(L".csv")))
            continue;
        auto day = parseDay(std::wstring_view(name).substr(8, 10));
        if (!day || (keepFrom && *day >= *keepFrom))
            continue;
        try {
            const auto attrs = GetFileAttributesW(item.path().c_str());
            if (attrs != INVALID_FILE_ATTRIBUTES &&
                (attrs & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT)))
                continue;
            LogFile file(item.path(), false);
            if (file.format(false, apps) == LogFile::Format::Invalid)
                continue;
            FILE_DISPOSITION_INFO disposition{TRUE};
            if (!SetFileInformationByHandle(file.handle, FileDispositionInfo, &disposition, sizeof(disposition)))
                throw fs::filesystem_error("Delete traffic log", item.path(),
                                           std::error_code(int(GetLastError()), std::system_category()));
        } catch (...) {
            failure = std::current_exception();
        }
    }
    if (failure)
        std::rethrow_exception(failure);
}
} // namespace

TrafficCounters sampleTraffic(const std::string& localIp, const std::string& adapter) {
    TrafficCounters result;
    result.note = "Adapter unavailable";
    IN_ADDR address{};
    if (localIp.find('\0') != std::string::npos || InetPtonA(AF_INET, localIp.c_str(), &address) != 1 ||
        !address.S_un.S_addr)
        return result;
    // The WinHTTP transport uses IPv4. Check all unicast addresses, including secondary IPs.
    MIB_UNICASTIPADDRESS_TABLE* raw = nullptr;
    if (GetUnicastIpAddressTable(AF_INET, &raw) != NO_ERROR)
        return result;
    std::unique_ptr<MIB_UNICASTIPADDRESS_TABLE, decltype(&FreeMibTable)> table(raw, FreeMibTable);
    for (ULONG i = 0; i < raw->NumEntries; ++i) {
        const auto& ip = raw->Table[i];
        if (ip.Address.Ipv4.sin_addr.S_un.S_addr != address.S_un.S_addr || ip.DadState != IpDadStatePreferred)
            continue;
        MIB_IF_ROW2 iface{};
        iface.InterfaceLuid = ip.InterfaceLuid;
        if (GetIfEntry2(&iface) != NO_ERROR)
            return TrafficCounters{"", "", "Adapter unavailable"};
        wchar_t text[40]{};
        if (!StringFromGUID2(iface.InterfaceGuid, text, 40))
            return TrafficCounters{"", "", "Adapter unavailable"};
        auto guid = utf8(text);
        if (!adapter.empty() && adapter != guid)
            continue;
        if (!result.guid.empty())
            return TrafficCounters{"", "", "Ambiguous adapter"};
        result.guid = std::move(guid);
        result.name = utf8(iface.Alias);
        const auto& flags = iface.InterfaceAndOperStatusFlags;
        if (!flags.HardwareInterface || flags.FilterInterface || iface.Type == IF_TYPE_SOFTWARE_LOOPBACK ||
            iface.Type == IF_TYPE_TUNNEL || iface.Type == IF_TYPE_PPP) {
            result.note = "Physical adapter unknown";
            continue;
        }
        if (iface.OperStatus != IfOperStatusUp || flags.NotMediaConnected || flags.LowPower || flags.Paused)
            continue;
        result.received = iface.InOctets;
        result.sent = iface.OutOctets;
        result.addressCreated = ip.CreationTimeStamp.QuadPart;
        result.valid = true;
        result.note.clear();
    }
    return result;
}

namespace {
constexpr auto checkpointFile = L"traffic-resume.json";
constexpr DWORD maxCheckpoint = 16384;

// A Stop can land in tomorrow's CSV. Track the sample file and any later log, so a
// locked, unconsumed checkpoint cannot be replayed after another run wrote new rows.
nlohmann::json logEvidence(const fs::path& directory, const std::string& date, const char*& status) {
    status = "invalid_day";
    const std::wstring day(date.begin(), date.end());
    if (!parseDay(day))
        throw std::runtime_error("Invalid traffic checkpoint date");
    status = "evidence_read_failed";
    nlohmann::json files = nlohmann::json::object();
    for (const auto& item : fs::directory_iterator(directory)) {
        const auto name = item.path().filename().wstring();
        if (name.size() != 22 || !name.starts_with(L"traffic-") || !name.ends_with(L".csv"))
            continue;
        const auto part = name.substr(8, 10);
        if (part < day || !parseDay(part))
            continue;
        const auto attrs = GetFileAttributesW(item.path().c_str());
        if (attrs == INVALID_FILE_ATTRIBUTES || (attrs & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT)))
            continue;
        files[std::string(part.begin(), part.end())] = {item.file_size(),
                                                       item.last_write_time().time_since_epoch().count()};
    }
    return files;
}
} // namespace

// Only accept a single, ordinary file. Delete through the same handle before returning its contents.
std::optional<TrafficCheckpoint> takeTrafficCheckpoint(const fs::path& directory, const char** reason) {
    const char* unused = nullptr;
    auto& status = reason ? *reason : unused;
    status = "directory_failed";
    if (!fs::exists(directory)) {
        status = "missing";
        return {};
    }
    requireDirectory(directory);
    status = "open_failed";
    const auto path = directory / checkpointFile;
    if (!fs::exists(path)) {
        status = "missing";
        return {};
    }
    LogFile file(path, false);
    status = "unsafe_file";
    BY_HANDLE_FILE_INFORMATION info{};
    if (!GetFileInformationByHandle(file.handle, &info) || info.nNumberOfLinks != 1 ||
        (info.dwFileAttributes & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT)))
        throw std::runtime_error("Unsafe traffic checkpoint");
    if (info.nFileSizeHigh || info.nFileSizeLow > maxCheckpoint) {
        status = "too_large";
        return {};
    }
    status = "read_failed";
    std::string data(info.nFileSizeLow, '\0');
    DWORD count = 0;
    if (!ReadFile(file.handle, data.data(), DWORD(data.size()), &count, nullptr) || count != data.size())
        throw std::runtime_error("Cannot read traffic checkpoint");
    try {
        status = "malformed";
        const auto doc = nlohmann::json::parse(data);
        if (doc.at("format") != "QuotaDesktop.Traffic.1") {
            status = "unsupported_format";
            return {};
        }
        status = "consume_failed";
        FILE_DISPOSITION_INFO remove{TRUE};
        if (!SetFileInformationByHandle(file.handle, FileDispositionInfo, &remove, sizeof(remove)))
            throw std::runtime_error("Cannot consume traffic checkpoint");
        const auto date = doc.at("day").get<std::string>();
        const auto& expected = doc.at("files");
        if (!expected.contains(date)) {
            status = "malformed";
            return {};
        }
        const auto actual = logEvidence(directory, date, status);
        if (actual != expected) {
            status = "evidence_changed";
            for (auto it = expected.begin(); it != expected.end(); ++it)
                if (!actual.contains(it.key())) {
                    status = "evidence_missing";
                    break;
                }
            return {};
        }
        status = "malformed";
        auto saved = doc.at("sample").get<TrafficCheckpoint>();
        saved.sourceDay = date;
        status = "loaded";
        return saved;
    } catch (const nlohmann::json::exception&) {
        status = "malformed";
        return {};
    }
}
void clearTrafficLogs(const fs::path& directory) {
    if (fs::exists(directory)) {
        takeTrafficCheckpoint(directory);
        cleanup(directory, {});
    }
}

TrafficWriter::TrafficWriter(fs::path path, bool apps) : directory(std::move(path)), applications(apps) {
    try {
        worker = std::thread(&TrafficWriter::run, this);
    } catch (...) {
        fail("worker_start_failed");
    }
}

TrafficWriter::~TrafficWriter() {
    finish();
}

void TrafficWriter::finish(const std::optional<TrafficCheckpoint>& checkpoint, const char** reason) {
    const char* unused = nullptr;
    auto& status = reason ? *reason : unused;
    status = "drain_failed";
    if (worker.joinable()) {
        {
            std::lock_guard lock(mutex);
            stopping = true;
            // One shared grace period for the whole queue, including Windows shutdown.
            stopDeadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(1500);
        }
        wake.notify_one();
        worker.join();
    }
    if (const auto failure = firstFailure.load()) {
        status = failure;
        return;
    }
    if (!checkpoint) {
        status = "no_checkpoint";
        return;
    }
    if (lastSampleFile.empty() && checkpoint->sourceDay.empty()) {
        status = "no_sample";
        return;
    }
    status = "directory_failed";
    requireDirectory(directory);
    const auto date = checkpoint->sourceDay.empty() ? lastSampleFile.filename().string().substr(8, 10)
                                                     : checkpoint->sourceDay;
    const auto files = logEvidence(directory, date, status);
    if (!files.contains(date)) {
        status = "evidence_missing";
        return;
    }
    status = "serialize_failed";
    const nlohmann::json doc = {{"format", "QuotaDesktop.Traffic.1"}, {"sample", *checkpoint},
                                {"day", date}, {"files", files}};
    const auto bytes = doc.dump();
    if (bytes.size() > maxCheckpoint) {
        status = "too_large";
        throw std::runtime_error("Traffic checkpoint too large");
    }
    // Publish a complete document without overwriting an unrecognized file.
    status = "create_failed";
    const auto path = directory / checkpointFile;
    const auto temp = directory / (L"traffic-resume-" + std::to_wstring(GetCurrentProcessId()) + L".tmp");
    HANDLE h = CreateFileW(temp.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW,
                           FILE_ATTRIBUTE_NORMAL | FILE_FLAG_WRITE_THROUGH, nullptr);
    if (h == INVALID_HANDLE_VALUE)
        throw std::runtime_error("Cannot create traffic checkpoint");
    DWORD count = 0;
    const bool ok = WriteFile(h, bytes.data(), DWORD(bytes.size()), &count, nullptr) && count == bytes.size();
    CloseHandle(h);
    if (!ok || !MoveFileExW(temp.c_str(), path.c_str(), MOVEFILE_WRITE_THROUGH)) {
        status = ok ? "publish_failed" : "write_failed";
        DeleteFileW(temp.c_str());
        throw std::runtime_error("Cannot write traffic checkpoint");
    }
    status = "saved";
}

void TrafficWriter::fail(const char* reason) {
    // takeError() acknowledges a UI notification, not the loss of a row.
    const char* empty = nullptr;
    firstFailure.compare_exchange_strong(empty, reason);
    failed = true;
}

void TrafficWriter::enqueue(TrafficRow row) {
    // Limit both queued rows and the size of a single API-derived record.
    size_t budget = 1024 * 1024;
    for (const auto& value : row) {
        if (value.size() > budget) {
            fail("row_too_large");
            return;
        }
        budget -= value.size();
    }
    try {
        std::lock_guard lock(mutex);
        if (!worker.joinable()) {
            fail("worker_unavailable");
            return;
        }
        const bool invalid = applications ? row.size() != 2 || row[1].find_first_of("\r\n") != std::string::npos : row.size() != columns;
        if (invalid || pending.size() >= 64) {
            fail(invalid ? "invalid_row" : "queue_full");
            return;
        }
        pending.push_back(std::move(row));
        wake.notify_one();
    } catch (...) {
        fail("enqueue_failed");
    }
}

bool TrafficWriter::append(const fs::path& file, const TrafficRow& row) {
    using namespace std::chrono;
    auto delay = 100ms;
    for (;;) {
        requireDirectory(directory);
        try {
            LogFile(file, true).append(row, applications);
            return true;
        } catch (const std::system_error& e) {
            if (e.code().category() != std::system_category() ||
                (e.code().value() != ERROR_SHARING_VIOLATION && e.code().value() != ERROR_LOCK_VIOLATION))
                throw;
            // Keep this row ahead of later samples until the spreadsheet releases the file.
            std::unique_lock lock(mutex);
            const auto now = steady_clock::now();
            if (stopping && now >= stopDeadline)
                return false;
            blocked = true;
            if (stopping)
                wake.wait_until(lock, std::min(stopDeadline, now + 100ms));
            else
                wake.wait_for(lock, delay, [this] { return stopping; });
            delay = std::min(delay * 2, 2000ms);
        }
    }
}

void TrafficWriter::run() {
    std::optional<std::chrono::sys_days> lastCleanup;
    for (;;) {
        TrafficRow row;
        {
            std::unique_lock lock(mutex);
            wake.wait(lock, [&] { return stopping || !pending.empty(); });
            if (pending.empty())
                return;
            row = std::move(pending.front());
            pending.pop_front();
        }
        const char* failure = "invalid_timestamp";
        try {
            const auto prefix = row.front().substr(0, 10);
            const std::wstring date(prefix.begin(), prefix.end());
            auto day = parseDay(date);
            if (!day)
                throw std::runtime_error("Invalid traffic timestamp");
            failure = "csv_write_failed";
            fs::create_directories(directory);
            const auto file = directory / (applications ? L"app-use-" + date + L".jsonl" : L"traffic-" + date + L".csv");
            if (!append(file, row)) {
                blocked = false;
                fail("csv_locked_at_shutdown");
                continue;
            }
            blocked = false;
            if (!applications && row[1] == "Sample")
                lastSampleFile = file;
            if (day != lastCleanup) {
                lastCleanup = day;
                failure = "csv_cleanup_failed";
                cleanup(directory, *day - std::chrono::days(30));
            }
        } catch (...) {
            blocked = false;
            fail(failure);
        }
    }
}
} // namespace quota
