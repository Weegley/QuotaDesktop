#include "traffic_io.h"
#include <windows.h>
#include <chrono>
#include <fstream>
#include <iostream>
#include <iterator>
#include <stdexcept>
#include <string_view>
#include <utility>

namespace {
using namespace quota;
namespace fs = std::filesystem;
using namespace std::chrono_literals;

void check(bool condition, const char* message) {
    if (!condition)
        throw std::runtime_error(message);
}

void checkReason(const char* reason, std::string_view expected) {
    if (!reason || expected != reason)
        throw std::runtime_error("Expected " + std::string(expected) + ", got " + (reason ? reason : "null"));
}

struct Fixture {
    fs::path root = fs::temp_directory_path() / ("QuotaTrafficTests-" + std::to_string(GetCurrentProcessId()) +
                                                 "-" + std::to_string(GetTickCount64()));
    Fixture() { check(fs::create_directory(root), "failed to create test directory"); }
    ~Fixture() {
        std::error_code ec;
        fs::remove_all(root, ec);
    }
};

TrafficRow row(std::string time) {
    TrafficRow result(35);
    result[0] = std::move(time);
    result[1] = "Sample";
    result[2] = " =SUM(1;2)";
    result[3] = "Судно \"А\"";
    result[14] = "18446744073709551615";
    result[20] = "-0.125";
    result[29] = "one\r\ntwo";
    result[30] = "10.0.0.1 (PC; \"Desk\")";
    result[31] = "10.0.0.2";
    result[32] = "10.0.0.3";
    result[33] = "10.0.0.3=BRIDGE";
    result[34] = "10.0.0.3=02:11:22:33:44:55";
    return result;
}

std::string contents(const fs::path& file) {
    std::ifstream in(file, std::ios::binary);
    return {std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
}

template <class Predicate> bool waitFor(Predicate predicate) {
    auto end = std::chrono::steady_clock::now() + 5s;
    while (!predicate()) {
        if (std::chrono::steady_clock::now() >= end)
            return false;
        std::this_thread::sleep_for(10ms);
    }
    return true;
}

void testCheckpoint(const fs::path& dir) {
    const char* reason = nullptr;
    check(!takeTrafficCheckpoint(dir, &reason), "checkpoint in missing directory");
    checkReason(reason, "missing");
    TrafficCheckpoint point{};
    point.accountKey = "account";
    point.received = 9'007'199'254'740'993ULL;
    point.pendingBytes = 643074;
    point.used = 22120.14;
    {
        TrafficWriter writer(dir);
        writer.finish(point, &reason);
        checkReason(reason, "no_sample");
    }
    auto save = [&] {
        TrafficWriter writer(dir);
        writer.enqueue(row("2026-03-31T23:59:59Z"));
        auto stop = row("2026-04-01T00:00:01Z");
        stop[1] = "Stop";
        writer.enqueue(std::move(stop));
        writer.finish(point, &reason);
        checkReason(reason, "saved");
    };
    save();
    HANDLE lock = CreateFileW((dir / "traffic-resume.json").c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr,
                              OPEN_EXISTING, 0, nullptr);
    check(lock != INVALID_HANDLE_VALUE, "cannot lock checkpoint");
    bool refused = false;
    try {
        takeTrafficCheckpoint(dir, &reason);
    } catch (const fs::filesystem_error&) {
        refused = true;
    }
    CloseHandle(lock);
    check(refused, "locked checkpoint was consumed");
    checkReason(reason, "open_failed");
    auto read = takeTrafficCheckpoint(dir, &reason);
    checkReason(reason, "loaded");
    check(read && read->received == point.received && read->used == point.used &&
              read->pendingBytes == point.pendingBytes, "checkpoint precision or midnight rollover");
    check(!takeTrafficCheckpoint(dir, &reason), "checkpoint replay");
    checkReason(reason, "missing");
    {
        TrafficWriter offline(dir);
        auto start = row("2026-04-01T00:01:00Z");
        start[1] = "Start";
        offline.enqueue(std::move(start));
        read.value().session = 0;
        offline.finish(read);
    }
    auto retry = takeTrafficCheckpoint(dir);
    check(retry && retry->sourceDay == "2026-03-31" && retry->used == point.used &&
              !retry->session && !takeTrafficCheckpoint(dir), "offline restart lost or duplicated quota");
    save();
    std::ofstream(dir / "traffic-2026-03-31.csv", std::ios::app) << "changed";
    check(!takeTrafficCheckpoint(dir, &reason), "modified CSV accepted");
    checkReason(reason, "evidence_changed");
    save();
    fs::remove(dir / "traffic-2026-04-01.csv");
    check(!takeTrafficCheckpoint(dir, &reason), "missing Stop CSV accepted");
    checkReason(reason, "evidence_missing");
    save();
    std::ofstream(dir / "traffic-2026-04-02.csv") << "later session";
    check(!takeTrafficCheckpoint(dir, &reason), "stale checkpoint accepted across UTC midnight");
    checkReason(reason, "evidence_changed");
    fs::remove(dir / "traffic-2026-04-02.csv");
    std::ofstream(dir / "traffic-resume.json") << R"({"format":"unknown"})";
    check(!takeTrafficCheckpoint(dir, &reason), "foreign checkpoint accepted");
    checkReason(reason, "unsupported_format");
    std::ofstream(dir / "traffic-resume.json") << "{";
    check(!takeTrafficCheckpoint(dir, &reason), "truncated checkpoint accepted");
    checkReason(reason, "malformed");
    {
        TrafficWriter writer(dir);
        writer.enqueue(row("2026-04-01T00:00:01Z"));
        bool rejected = false;
        try {
            writer.finish(point, &reason);
        } catch (const std::runtime_error&) {
            rejected = true;
        }
        check(rejected, "overwrote foreign checkpoint");
        checkReason(reason, "publish_failed");
    }
    check(contents(dir / "traffic-resume.json") == "{", "unrecognized file was deleted");
    fs::remove(dir / "traffic-resume.json");
    {
        TrafficWriter writer(dir);
        writer.enqueue(row("2026-04-01T00:00:01Z"));
        writer.enqueue(row("invalid"));
        check(waitFor([&] { return writer.takeError(); }), "writer should report invalid date");
        writer.finish(point, &reason);
        checkReason(reason, "invalid_timestamp");
        check(!takeTrafficCheckpoint(dir), "checkpoint saved after write failure");
    }
    save();
    clearTrafficLogs(dir);
    check(fs::is_empty(dir), "data reset left checkpoint");
}
void testBusyLog(const fs::path& dir) {
    const char* reason = nullptr;
    fs::create_directories(dir);
    const auto path = dir / "traffic-2026-04-01.csv";
    auto block = [&] {
        HANDLE h = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_ALWAYS, 0, nullptr);
        check(h != INVALID_HANDLE_VALUE, "failed to simulate spreadsheet");
        return h;
    };
    TrafficCheckpoint point{};
    point.used = 101.25;
    {
        auto reader = block();
        TrafficWriter writer(dir);
        writer.enqueue(row("2026-04-01T01:01:01Z"));
        writer.enqueue(row("2026-04-01T01:02:01Z"));
        check(waitFor([&] { return writer.retrying(); }), "no retry on locked CSV");
        std::this_thread::sleep_for(350ms);
        check(writer.retrying() && !writer.takeError(), "transient lock poisoned checkpoint");
        CloseHandle(reader);
        check(waitFor([&] { return contents(path).find("01:02:01Z") != std::string::npos; }),
              "queue did not drain after unlock");
        writer.finish(point);
        auto saved = takeTrafficCheckpoint(dir);
        check(saved && saved->used == point.used, "checkpoint after retry");
        auto data = contents(path);
        auto first = data.find("01:01:01Z");
        auto second = data.find("01:02:01Z");
        check(first < second && second != std::string::npos && first == data.rfind("01:01:01Z") &&
                  second == data.rfind("01:02:01Z"), "missing, reordered or duplicate CSV rows");
    }
    {
        auto reader = block();
        TrafficWriter writer(dir);
        writer.enqueue(row("2026-04-01T01:03:01Z"));
        check(waitFor([&] { return writer.retrying(); }), "no retry before shutdown");
        std::thread release([reader] { std::this_thread::sleep_for(250ms); CloseHandle(reader); });
        writer.finish(point);
        release.join();
        check(takeTrafficCheckpoint(dir).has_value() && contents(path).find("01:03:01Z") != std::string::npos,
              "unlock during shutdown");
    }
    {
        // Allow opening and reading the CSV, but lock the first byte of the next row.
        const auto before = contents(path);
        HANDLE reader = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE,
                                    nullptr, OPEN_EXISTING, 0, nullptr);
        OVERLAPPED range{};
        range.Offset = DWORD(before.size());
        check(reader != INVALID_HANDLE_VALUE &&
                  LockFileEx(reader, LOCKFILE_EXCLUSIVE_LOCK | LOCKFILE_FAIL_IMMEDIATELY, 0, 1, 0, &range),
              "failed to lock append range");
        TrafficWriter writer(dir);
        writer.enqueue(row("2026-04-01T01:03:30Z"));
        const bool retry = waitFor([&] { return writer.retrying(); });
        UnlockFileEx(reader, 0, 1, 0, &range);
        CloseHandle(reader);
        writer.finish(point);
        const auto after = contents(path);
        const auto pos = after.find("01:03:30Z");
        check(retry && after.starts_with(before) && pos != std::string::npos && pos == after.rfind("01:03:30Z")
                  && takeTrafficCheckpoint(dir).has_value(), "retry after locked write");
    }
    {
        auto reader = block();
        TrafficWriter writer(dir);
        for (int i = 0; i < 8; ++i)
            writer.enqueue(row("2026-04-01T01:04:01Z"));
        auto start = std::chrono::steady_clock::now();
        writer.finish(point, &reason);
        CloseHandle(reader);
        checkReason(reason, "csv_locked_at_shutdown");
        check(std::chrono::steady_clock::now() - start < 4s && writer.takeError() && !takeTrafficCheckpoint(dir),
              "locked shutdown exceeded shared deadline or saved invalid checkpoint");
    }
    {
        auto reader = block();
        TrafficWriter writer(dir);
        writer.enqueue(row("2026-04-01T01:05:00Z"));
        check(waitFor([&] { return writer.retrying(); }), "writer was not held before queue test");
        for (int i = 0; i < 65; ++i)
            writer.enqueue(row("2026-04-01T01:05:01Z"));
        CloseHandle(reader);
        check(writer.takeError(), "queue overflow not reported");
        writer.finish(point, &reason);
        checkReason(reason, "queue_full");
        check(!takeTrafficCheckpoint(dir), "queue overflow saved a checkpoint");
    }
}

void testLegacyLogs(const fs::path& dir) {
    fs::create_directories(dir);
    const auto current = dir / "traffic-2026-03-31.csv";
    const auto expired = dir / "traffic-2026-03-01.csv";
    const auto foreign = dir / "traffic-2026-02-28.csv";
    const std::string oldHeader =
        "\xEF\xBB\xBF"
        "TimestampUTC;Event;Account;Carrier;Connected;QuotaLimitMB;QuotaUsedMB;QuotaRemainingMB;QuotaDeltaMB;"
        "QuotaUpdatedUTC;QuotaValid;AdapterName;AdapterGuid;LocalIP;ReceivedBytes;SentBytes;ReceivedDeltaBytes;"
        "SentDeltaBytes;TotalDeltaBytes;TotalDeltaMB;DifferenceMB;IntervalSeconds;DeviceCount;DeviceLimit;"
        "DeviceIPs;DeviceSessions;AddedDevices;RemovedDevices;DevicesValid;Notes;WhitelistedDevices;UnknownDevices;"
        "LocalDeviceIP;DeviceNetBIOS\r\n";
    const auto original = oldHeader + "2026-03-31T00:00:00Z;Start" + std::string(32, ';') + "\r\n";
    std::ofstream(current, std::ios::binary) << original;
    std::ofstream(expired, std::ios::binary) << oldHeader;
    const auto other = oldHeader.substr(0, oldHeader.size() - 2) + ";Other\r\n";
    std::ofstream(foreign, std::ios::binary) << other;
    {
        TrafficWriter writer(dir);
        writer.enqueue(row("2026-03-31T23:59:00Z"));
        TrafficRow empty(35);
        empty[0] = "2026-03-31T23:59:59Z";
        empty[1] = "Stop";
        writer.enqueue(std::move(empty));
        writer.enqueue(row("2026-04-01T00:00:00Z"));
        writer.finish();
        check(!writer.takeError(), "legacy CSV rejected");
    }
    const auto data = contents(current);
    check(data.starts_with(original + "2026-03-31T23:59:00Z;Sample;") &&
              data.ends_with("\"one\r\ntwo, DeviceMAC=10.0.0.3=02:11:22:33:44:55\";"
                             "\"10.0.0.1 (PC; \"\"Desk\"\")\";10.0.0.2;10.0.0.3;10.0.0.3=BRIDGE\r\n"
                             "2026-03-31T23:59:59Z;Stop" + std::string(32, ';') + "\r\n"),
          "legacy rows, notes or column count changed");
    const auto next = contents(dir / "traffic-2026-04-01.csv");
    check(next.find(";DeviceNetBIOS;DeviceMAC\r\n") != std::string::npos &&
              next.ends_with(";10.0.0.3=02:11:22:33:44:55\r\n"), "legacy schema persisted past midnight");
    check(!fs::exists(expired) && contents(foreign) == other, "legacy retention or header recognition");
    clearTrafficLogs(dir);
    check(!fs::exists(current) && contents(foreign) == other, "legacy reset or header recognition");
}

void testLogs(const fs::path& dir) {
    const auto first = dir / "traffic-2026-03-31.csv";
    const auto next = dir / "traffic-2026-04-01.csv";
    clearTrafficLogs(dir);
    check(!fs::exists(dir), "reset created a log directory");
    {
        TrafficWriter writer(dir);
        check(!fs::exists(dir), "idle writer created a log directory");
        writer.enqueue(row("2026-03-31T23:59:59Z"));
        check(waitFor([&] { return contents(first).ends_with("10.0.0.3=BRIDGE;10.0.0.3=02:11:22:33:44:55\r\n"); }),
              "CSV unavailable during logging");
        check(!writer.takeError(), "unexpected write failure");
    }
    const auto csv = contents(first);
    check(csv.starts_with("\xEF\xBB\xBF"
                          "TimestampUTC;Event;Account;Carrier;Connected;") &&
              csv.find("Notes;WhitelistedDevices;UnknownDevices;LocalDeviceIP;DeviceNetBIOS;DeviceMAC\r\n") !=
                  std::string::npos,
          "unexpected CSV schema");
    check(csv.find(";Sample;\"' =SUM(1;2)\";\"Судно \"\"А\"\"\";") != std::string::npos,
          "formula escaping or UTF-8");
    check(csv.find(";18446744073709551615;") != std::string::npos && csv.find(";-0.125;") != std::string::npos,
          "numeric values changed");
    check(csv.ends_with(";\"one\r\ntwo\";\"10.0.0.1 (PC; \"\"Desk\"\")\";10.0.0.2;10.0.0.3;10.0.0.3=BRIDGE;"
                        "10.0.0.3=02:11:22:33:44:55\r\n"),
          "bad CSV quoting");

    // At midnight the March 1 file falls outside the inclusive 31-day window.
    const auto expired = dir / "traffic-2026-03-01.csv";
    const auto oldest = dir / "traffic-2026-03-02.csv";
    const auto foreign = dir / "traffic-2026-01-01.csv";
    const auto invalid = dir / "traffic-2026-02-29.csv";
    const auto other = dir / "traffic-2026-02-28.csv.bak";
    const auto folder = dir / "traffic-2025-12-31.csv";
    const auto link = dir / "traffic-2026-02-20.csv";
    for (const auto& file : {expired, oldest, invalid, other})
        fs::copy_file(first, file);
    std::error_code linkError;
    fs::create_hard_link(other, link, linkError); // Some temporary volumes lack hard link support.
    fs::create_directory(folder);
    std::ofstream(foreign) << "not ours";
    {
        TrafficWriter writer(dir);
        writer.enqueue(row("2026-03-31T23:59:59Z"));
        writer.enqueue(row("2026-04-01T00:00:00Z"));
    }
    check(contents(first) == csv + csv.substr(csv.find("\r\n") + 2), "duplicate header after restart");
    check(contents(next).find("2026-04-01T00:00:00Z;Sample;") != std::string::npos, "UTC rollover or drain");
    check(!fs::exists(expired) && fs::exists(oldest), "incorrect retention cutoff");
    check(contents(foreign) == "not ours" && fs::exists(invalid) && fs::exists(other) && fs::is_directory(folder),
          "retention touched an unrelated file");
    check(linkError || fs::exists(link), "retention deleted a hard link");
    {
        TrafficWriter writer(dir);
        writer.enqueue(row("2026-01-01T00:00:00Z"));
        check(waitFor([&] { return writer.takeError(); }), "foreign header accepted");
        check(!writer.takeError(), "error flag did not clear");
        if (!linkError) {
            writer.enqueue(row("2026-02-20T00:00:00Z"));
            check(waitFor([&] { return writer.takeError(); }), "append to a hard link accepted");
            check(contents(other) == csv, "writer modified the linked file");
        }
        auto oversized = row("2026-04-01T00:00:30Z");
        oversized[29].resize(1024 * 1024, 'a');
        writer.enqueue(std::move(oversized));
        check(writer.takeError(), "oversized record entered the queue");
        writer.enqueue(row("2026-04-01T00:01:00Z"));
        const char* reason = nullptr;
        writer.finish(TrafficCheckpoint{}, &reason);
        checkReason(reason, "csv_write_failed"); // First failure survives subsequent errors and recovery.
    }
    check(contents(foreign) == "not ours" && contents(next).find("00:01:00Z") != std::string::npos,
          "writer did not recover after error");
    clearTrafficLogs(dir);
    check(!fs::exists(first) && !fs::exists(next) && !fs::exists(oldest), "explicit reset left generated logs");
    check(contents(foreign) == "not ours" && fs::exists(invalid) && fs::exists(other) && fs::is_directory(folder),
          "explicit reset touched an unrelated file");
    check(linkError || fs::exists(link), "explicit reset deleted a hard link");
}
} // namespace

int main(int argc, char** argv) try {
    if (argc == 4 && std::string_view(argv[1]) == "--adapter") {
        auto sample = quota::sampleTraffic(argv[2], argv[3]);
        check(sample.valid && sample.guid == argv[3], "physical adapter not verified");
        check(sample.addressCreated != 0, "address creation timestamp unavailable");
        check(!quota::sampleTraffic(argv[2], "{00000000-0000-0000-0000-000000000000}").valid,
              "accepted mismatched interface");
        std::cout << sample.received << " " << sample.sent << "\n";
        return 0;
    }
    Fixture fixture;
    testLogs(fixture.root / "TrafficLogs");
    testLegacyLogs(fixture.root / "legacy");
    testCheckpoint(fixture.root / "restart");
    testBusyLog(fixture.root / "busy");
    for (const auto& ip : {"", "invalid", "0.0.0.0", "127.0.0.1"}) {
        auto sample = quota::sampleTraffic(ip, {});
        check(!sample.valid && !sample.note.empty(), "unavailable or loopback interface accepted");
    }
    check(!quota::sampleTraffic("127.0.0.1", "{00000000-0000-0000-0000-000000000000}").valid,
          "ignored adapter binding");
    std::cout << "Traffic I/O tests passed\n";
} catch (const std::exception& error) {
    std::cerr << error.what() << '\n';
    return 1;
}
