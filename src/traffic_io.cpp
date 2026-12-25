#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#include <iphlpapi.h>
#include <objbase.h>

#include "traffic_io.h"
#include <algorithm>
#include <chrono>
#include <exception>
#include <memory>
#include <stdexcept>
#include <string_view>
#include <utility>

namespace quota {
namespace fs = std::filesystem;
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
    "LocalDeviceIP;DeviceNetBIOS\r\n";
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

    bool owned(bool allowEmpty) const {
        BY_HANDLE_FILE_INFORMATION info{};
        if (!GetFileInformationByHandle(handle, &info))
            throw std::runtime_error("Cannot inspect traffic log");
        if (info.nNumberOfLinks != 1 ||
            (info.dwFileAttributes & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT)))
            return false;
        if (!info.nFileSizeLow && !info.nFileSizeHigh)
            return allowEmpty;
        char buffer[header.size()];
        DWORD count = 0;
        if (!ReadFile(handle, buffer, sizeof(buffer), &count, nullptr))
            throw std::runtime_error("Cannot read traffic log header");
        return std::string_view(buffer, count) == header;
    }

    void append(std::string line) const {
        LARGE_INTEGER end{};
        if (!owned(true) || !SetFilePointerEx(handle, {}, &end, FILE_END))
            throw std::runtime_error("Unexpected traffic log");
        if (!end.QuadPart)
            line.insert(0, header);
        DWORD count = 0;
        if (!WriteFile(handle, line.data(), DWORD(line.size()), &count, nullptr) || count != line.size()) {
            // Roll back a partial row (for example, when the disk fills up).
            if (SetFilePointerEx(handle, end, nullptr, FILE_BEGIN))
                SetEndOfFile(handle);
            throw std::runtime_error("Cannot write traffic log");
        }
    }
};

void cleanup(const fs::path& directory, std::optional<sys_days> keepFrom) {
    requireDirectory(directory);
    std::exception_ptr failure;
    for (const auto& item : fs::directory_iterator(directory)) {
        const auto name = item.path().filename().wstring();
        if (name.size() != 22 || !name.starts_with(L"traffic-") || !name.ends_with(L".csv"))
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
            if (!file.owned(false))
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

void clearTrafficLogs(const fs::path& directory) {
    if (fs::exists(directory))
        cleanup(directory, {});
}

TrafficWriter::TrafficWriter(fs::path path) : directory(std::move(path)) {
    try {
        worker = std::thread(&TrafficWriter::run, this);
    } catch (...) {
        failed = true;
    }
}

TrafficWriter::~TrafficWriter() {
    if (worker.joinable()) {
        {
            std::lock_guard lock(mutex);
            stopping = true;
        }
        wake.notify_one();
        worker.join();
    }
}

void TrafficWriter::enqueue(TrafficRow row) {
    // Limit both queued rows and the size of a single API-derived record.
    size_t budget = 1024 * 1024;
    for (const auto& value : row) {
        if (value.size() > budget) {
            failed = true;
            return;
        }
        budget -= value.size();
    }
    try {
        std::lock_guard lock(mutex);
        if (!worker.joinable() || row.size() != columns || pending.size() >= 64) {
            failed = true;
            return;
        }
        pending.push_back(std::move(row));
        wake.notify_one();
    } catch (...) {
        failed = true;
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
        try {
            const auto prefix = row.front().substr(0, 10);
            const std::wstring date(prefix.begin(), prefix.end());
            auto day = parseDay(date);
            if (!day)
                throw std::runtime_error("Invalid traffic timestamp");
            fs::create_directories(directory);
            requireDirectory(directory);
            LogFile(directory / (L"traffic-" + date + L".csv"), true).append(csv(row));
            if (day != lastCleanup) {
                lastCleanup = day;
                cleanup(directory, *day - std::chrono::days(30));
            }
        } catch (...) {
            failed = true;
        }
    }
}
} // namespace quota
