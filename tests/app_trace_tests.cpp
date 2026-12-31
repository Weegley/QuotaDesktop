#include "app_trace.h"
#include "collector_task.h"
#include <windows.h>
#include <algorithm>
#include <cassert>
#include <cstring>
#include <iostream>

// These test definitions satisfy the collector's task API from the test object.
// The real scheduler implementation in the static library is never invoked.
namespace {
enum class Launch { Normal, Crash, Pending, WrongPath, EarlyFailure, Refused, PathError };
Launch launch = Launch::Normal;
std::wstring pendingPipe;
std::wstring fixturePath() {
    std::wstring path(32768, L'\0');
    DWORD size = DWORD(path.size());
    assert(QueryFullProcessImageNameW(GetCurrentProcess(), 0, path.data(), &size));
    path.resize(size);
    return path;
}
} // namespace

namespace quota {
std::wstring collectorPath() {
    if (launch == Launch::PathError)
        throw ERROR_FILE_NOT_FOUND;
    return fixturePath() + (launch == Launch::WrongPath ? L".different" : L"");
}

bool sameCollectorUser(void*) {
    return false; // Never permit a real elevated collector in this test.
}

unsigned long runCollectorTask(const std::wstring& argument) {
    assert(argument.starts_with(std::to_wstring(GetCurrentProcessId()) + L".{"));
    assert(argument.find_first_of(L" /\\") == std::wstring::npos);
    if (launch == Launch::Pending) {
        pendingPipe = LR"(\\.\pipe\QuotaDesktop.AppTrace.)" + argument.substr(argument.find(L'.') + 1, 38);
        return ERROR_SUCCESS;
    }
    if (launch == Launch::Refused)
        return ERROR_SERVICE_DISABLED;
    auto path = fixturePath();
    const auto mode = launch == Launch::Crash ? L" --crash "
                    : launch == Launch::EarlyFailure ? L" --fail "
                                                     : L" --scheduled ";
    auto command = L"\"" + path + L"\"" + mode + argument;
    STARTUPINFOW startup{sizeof(startup)};
    PROCESS_INFORMATION info{};
    if (!CreateProcessW(path.c_str(), command.data(), nullptr, nullptr, FALSE, 0, nullptr, nullptr, &startup,
                        &info))
        return GetLastError();
    CloseHandle(info.hThread);
    CloseHandle(info.hProcess);
    return ERROR_SUCCESS;
}
} // namespace quota

using namespace quota;
using namespace quota::app_trace_detail;

namespace {
constexpr Address local{0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 255, 255, 192, 0, 2, 10};
constexpr Address remote{0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 255, 255, 203, 0, 113, 8};
constexpr Address local6{0x20, 1, 0x0d, 0xb8, 0, 1, 0, 0, 0, 0, 0, 0, 0, 0, 0, 1};
constexpr Address remote6{0x20, 1, 0x0d, 0xb8, 0, 2, 0, 0, 0, 0, 0, 0, 0, 0, 0, 2};
constexpr Address selected[]{local, local6};

void networkEvents() {
    std::array<std::uint8_t, 36> v4{0x34, 0x12, 0, 0, 0x78, 0x56, 0, 0, 203, 0, 113, 8, 192, 0, 2, 10};
    Packet packet;
    for (unsigned id : {10, 11, 42, 43}) {
        assert(decode(id, 0, v4, packet) == Result::Data);
        assert(packet.pid == 0x1234 && packet.bytes == 0x5678);
        assert(packet.source == local && packet.destination == remote && packet.received == (id % 2 == 1));
        assert(selectEndpoints(packet, selected, {}));
        assert(decode(id, 1, v4, packet) == Result::Invalid);
        assert(decode(id, 0, std::span(v4).first(15), packet) == Result::Invalid);
    }
    for (unsigned id : {12, 13, 14, 30, 48, 60})
        assert(decode(id, 0, v4, packet) == Result::Ignored);
    std::swap_ranges(v4.begin() + 8, v4.begin() + 12, v4.begin() + 12);
    assert(decode(43, 0, v4, packet) == Result::Data);
    assert(selectEndpoints(packet, selected, {}));
    assert(packet.source == local && packet.destination == remote);
    assert(decode(42, 0, v4, packet) == Result::Data);
    assert(!selectEndpoints(packet, selected, {}));
    v4[4] = v4[5] = 0;
    assert(decode(42, 0, v4, packet) == Result::Ignored);

    std::array<std::uint8_t, 60> v6{0, 0, 0, 0, 0xff, 0xff, 0xff, 0xff};
    std::copy(remote6.begin(), remote6.end(), v6.begin() + 8);
    std::copy(local6.begin(), local6.end(), v6.begin() + 24);
    for (unsigned id : {26, 27, 58, 59}) {
        assert(decode(id, 0, v6, packet) == Result::Data);
        assert(!packet.pid && packet.bytes == 0xffffffff && packet.received == (id % 2 == 1));
        assert(packet.source == local6 && packet.destination == remote6);
        assert(selectEndpoints(packet, selected, {}));
        assert(decode(id, 0, std::span(v6).first(39), packet) == Result::Invalid);
    }
}

void interfaces() {
    constexpr Address group{0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 255, 255, 239, 255, 255, 250};
    Packet outgoing{local, group, 42, 84, false}, incoming{remote, group, 42, 84, true};
    assert(selectEndpoints(outgoing, selected, {}) && outgoing.destination == group);
    assert(!selectEndpoints(incoming, selected, {})); // No adapter-specific endpoint.

    Packet p{local, remote, 42, 84, false};
    Address another[]{remote}, duplicate[]{local};
    assert(!selectEndpoints(p, {}, {}));
    assert(!selectEndpoints(p, selected, another));   // Remote address belongs to another local NIC.
    assert(!selectEndpoints(p, selected, duplicate)); // Same address on multiple NICs.
    p.destination = local;
    assert(!selectEndpoints(p, selected, {}));
    p = {remote6, local6, 42, 84, true};
    assert(selectEndpoints(p, selected, {}));
    assert(p.source == local6 && p.destination == remote6);
}

constexpr std::int64_t testMinute = 1700000040;
void eventTimestamps() {
    constexpr std::uint64_t epoch = 116444736000000000ULL;
    constexpr auto first = epoch + testMinute * 10000000ULL;
    assert(!eventMinute(0));
    assert(eventMinute(first - 1) == testMinute - 60);
    assert(eventMinute(first) == testMinute);
    assert(eventMinute(first + 599999999) == testMinute);
    assert(eventMinute(first + 600000000) == testMinute + 60);
}

constexpr auto testGuid = "{01234567-89AB-CDEF-0123-456789ABCDEF}";

constexpr auto idleGuid = "{01234567-89AB-CDEF-0123-456789ABCDE0}";
// Exercise the production parent against a synthetic child. This test executable
// never calls the ETW controller or requests elevation, even with a valid GUID.
int fixture(std::string_view arg, std::string_view mode) {
    auto first = arg.find('.');
    if (first == std::string_view::npos || arg.size() != first + 78 ||
        (arg.substr(first + 40) != testGuid && arg.substr(first + 40) != idleGuid))
        return ERROR_INVALID_PARAMETER;
    std::string name = R"(\\.\pipe\QuotaDesktop.AppTrace.)" + std::string(arg.substr(first + 1, 38));
    HANDLE pipe = CreateFileA(name.c_str(), GENERIC_READ | GENERIC_WRITE, 0, nullptr, OPEN_EXISTING,
                              SECURITY_SQOS_PRESENT | SECURITY_ANONYMOUS, nullptr);
    if (pipe == INVALID_HANDLE_VALUE)
        return int(GetLastError());
    ULONG server = 0;
    assert(GetNamedPipeServerProcessId(pipe, &server) && std::to_string(server) == arg.substr(0, first));
    bool service = false;
    if (mode != "--app-trace-helper") {
        char signal = 0;
        DWORD read = 0;
        if (!ReadFile(pipe, &signal, 1, &read, nullptr) || read != 1 || (signal != 's' && signal != 'v'))
            return ERROR_ACCESS_DENIED;
        service = signal == 'v';
        if (mode == "--fail")
            return ERROR_BAD_ENVIRONMENT; // Synthetic failure immediately after acknowledgement.
    }
    // Fixed wire prefix: received, sent, lost, lost buffers, local and remote
    // addresses, UTC minute and an idle flag. The UTF-8 basename, when known, follows.
    std::array<std::uint8_t, 110> wire{21};
    wire[8] = 10;
    wire[16] = 7;
    wire[24] = 2;
    std::copy(local.begin(), local.end(), wire.begin() + 32);
    std::copy(remote.begin(), remote.end(), wire.begin() + 48);
    std::memcpy(wire.data() + 64, &testMinute, sizeof(testMinute));
    bool idle = arg.substr(first + 40) == idleGuid;
    if (idle) {
        wire = {};
        wire[72] = 1;
    }
    DWORD written = 0;
    assert(WriteFile(pipe, wire.data(), 73, &written, nullptr) && written == 73);
    if (mode == "--crash")
        return int(0xc0000005u); // Exit with the dump's status, without triggering WER.
    auto deadline = GetTickCount64() + 5000;
    DWORD available = 0;
    while (GetTickCount64() < deadline && PeekNamedPipe(pipe, nullptr, 0, nullptr, &available, nullptr) &&
           !available)
        Sleep(5);
    if (!available)
        return ERROR_TIMEOUT;
    if (idle) {
        CloseHandle(pipe);
        return ERROR_SUCCESS;
    }
    wire[16] = wire[24] = 0;
    constexpr auto second = -(testMinute + 23);
    std::memcpy(wire.data() + 64, &second, sizeof(second));
    std::string_view nameSent = service ? "svchost.exe:DoSvc" : "test.exe";
    std::copy(nameSent.begin(), nameSent.end(), wire.begin() + 73);
    DWORD length = 73 + DWORD(nameSent.size());
    assert(WriteFile(pipe, wire.data(), length, &written, nullptr) && written == length);
    CloseHandle(pipe);
    return ERROR_SUCCESS;
}

void offlinePipe(bool scheduled, bool matching = false) {
    AppCollector collector;
    collector.start(testGuid, false, scheduled, matching);
    auto deadline = GetTickCount64() + 5000;
    auto batch = collector.drain();
    while (!batch.error && !batch.running && GetTickCount64() < deadline) {
        Sleep(10);
        batch = collector.drain();
    }
    assert(batch.running && !batch.error && batch.flows.size() == 1);
    assert(batch.lost == 7 && batch.lostBuffers == 2 && batch.unknown == 31);
    assert(batch.flows.front().app.empty() && batch.flows.front().received == 21 &&
           batch.flows.front().sent == 10);
    assert(batch.flows.front().minuteUtc == testMinute);
    assert(batch.flows.front().local == "192.0.2.10" && batch.flows.front().remote == "203.0.113.8");
    batch = collector.drain();
    assert(batch.running && batch.flows.empty() && !batch.lost && !batch.lostBuffers && !batch.unknown);
    collector.stop();
    batch = collector.drain();
    assert(!batch.running && !batch.error && batch.flows.size() == 1);
    assert(batch.flows.front().app == (matching ? "svchost.exe:DoSvc" : "test.exe") && !batch.unknown);
    assert(batch.flows.front().minuteUtc == testMinute && batch.flows.front().secondUtc == testMinute + 23);
    assert(collector.drain().flows.empty());
    collector.start(idleGuid, false, scheduled);
    deadline = GetTickCount64() + 5000;
    do {
        Sleep(10);
        batch = collector.drain();
    } while (!batch.error && !batch.waiting && GetTickCount64() < deadline);
    assert(!batch.running && batch.waiting && !batch.error && batch.flows.empty());
    assert(collector.drain().waiting);
    collector.stop();
    assert(!collector.drain().waiting);
}

void recovery() {
    AppCollector collector;
    CollectorRecovery policy;
    launch = Launch::Crash;
    collector.start(testGuid, false, true);
    auto deadline = GetTickCount64() + 5000;
    AppBatch failure;
    unsigned count = 0;
    do {
        Sleep(10);
        failure = collector.drain();
        count += unsigned(failure.flows.size());
    } while (!failure.error && GetTickCount64() < deadline);
    assert(count == 1 && failure.error == 0xc0000005u && failure.unexpectedExit);
    auto retained = collector.drain();
    assert(!retained.unexpectedExit && retained.error == failure.error && retained.flows.empty());
    policy.observe(100, retained, false);
    assert(!policy.due);
    for (auto error : {ERROR_ACCESS_DENIED, ERROR_PRIVILEGE_NOT_HELD, ERROR_CANCELLED, ERROR_INVALID_DATA}) {
        AppBatch refused;
        refused.unexpectedExit = true;
        refused.error = error;
        policy.observe(100, refused, false);
        assert(!policy.due);
    }
    policy.observe(100, failure, true);
    assert(!policy.due);
    policy.observe(100, failure, false);
    assert(!policy.take(1099) && policy.take(1100) && !policy.take(1100));
    policy.observe(1200, retained, false);
    assert(!policy.take(6199) && policy.take(6200));
    policy.observe(6300, failure, false);
    assert(!policy.take(36299) && policy.take(36300));
    policy.observe(36400, failure, false);
    assert(!policy.take(1000000));
    launch = Launch::Normal;
    collector.start(testGuid, false, true);
    deadline = GetTickCount64() + 5000;
    AppBatch ok;
    do {
        Sleep(10);
        ok = collector.drain();
    } while (!ok.running && GetTickCount64() < deadline);
    assert(ok.running && policy.observe(37000, ok, false));
    assert(!policy.observe(97000, ok, false) && !policy.attempts);
    collector.stop();
    assert(!collector.drain().unexpectedExit);
}

void scheduledFailures() {
    AppCollector collector;
    for (auto mode : {Launch::EarlyFailure, Launch::WrongPath, Launch::Refused, Launch::PathError}) {
        launch = mode;
        collector.start(testGuid, false, true);
        auto deadline = GetTickCount64() + 5000;
        auto batch = collector.drain();
        while (!batch.error && GetTickCount64() < deadline) {
            Sleep(10);
            batch = collector.drain();
        }
        DWORD expected = mode == Launch::EarlyFailure ? ERROR_BAD_ENVIRONMENT
                         : mode == Launch::WrongPath  ? ERROR_ACCESS_DENIED
                         : mode == Launch::Refused    ? ERROR_SERVICE_DISABLED
                                                      : ERROR_GEN_FAILURE;
        assert(batch.error == expected && !batch.running && batch.flows.empty());
    }
    launch = Launch::Pending;
    collector.start(testGuid, false, true);
    assert(!collector.drain().error);
    collector.stop();
    auto batch = collector.drain();
    assert(!batch.error && !batch.running && !batch.waiting);
    // A delayed launch from the cancelled request must not reach the next collector.
    launch = Launch::Normal;
    collector.start(testGuid, false, true);
    HANDLE stale = CreateFileW(pendingPipe.c_str(), GENERIC_READ | GENERIC_WRITE, 0, nullptr, OPEN_EXISTING,
                               SECURITY_SQOS_PRESENT | SECURITY_ANONYMOUS, nullptr);
    assert(stale == INVALID_HANDLE_VALUE && GetLastError() == ERROR_FILE_NOT_FOUND);
    auto deadline = GetTickCount64() + 5000;
    do {
        Sleep(10);
        batch = collector.drain();
    } while (!batch.error && !batch.running && GetTickCount64() < deadline);
    assert(batch.running && !batch.error && batch.flows.size() == 1);
    collector.stop();
    batch = collector.drain();
    assert(!batch.running && !batch.error && batch.flows.size() == 1 &&
           batch.flows.front().app == "test.exe");
}

void lifecycle() {
    // Invalid requests must fail before opening a pipe or starting a trace.
    AppCollector collector;
    assert(!collector.drain().running);
    collector.start("invalid", false);
    auto batch = collector.drain();
    assert(!batch.running && batch.error == ERROR_INVALID_PARAMETER && batch.flows.empty());
    collector.stop();
    assert(collector.drain().error == ERROR_INVALID_PARAMETER);
    assert(runAppTraceHelper(L"") == ERROR_INVALID_PARAMETER);
    assert(runScheduledCollector(L"") == ERROR_INVALID_PARAMETER);
    assert(runScheduledCollector(L"--install") == ERROR_INVALID_PARAMETER);
    assert(runAppTraceHelper(L"1.\\\\.\\pipe\\other") == ERROR_INVALID_PARAMETER);
    constexpr auto pair = L".{01234567-89AB-CDEF-0123-456789ABCDEF}.{01234567-89AB-CDEF-0123-456789ABCDEF}";
    assert(runAppTraceHelper(L"0" + std::wstring(pair)) == ERROR_INVALID_PARAMETER);
    assert(runScheduledCollector(L"01" + std::wstring(pair)) == ERROR_INVALID_PARAMETER);
    assert(runScheduledCollector(std::to_wstring(GetCurrentProcessId()) + pair) == ERROR_INVALID_PARAMETER);
    assert(runAppTraceHelper(L"4294967296" + std::wstring(pair)) == ERROR_INVALID_PARAMETER);
    assert(runAppTraceHelper(std::to_wstring(GetCurrentProcessId()) + pair) == ERROR_INVALID_PARAMETER);
    assert(runAppTraceHelper(L"1" + std::wstring(pair) + L"x") == ERROR_INVALID_PARAMETER);
}
} // namespace

int main(int argc, char** argv) {
    if (argc == 2 && std::string_view(argv[1]) == "--services") {
        for (const auto& [pid, name] : dedicatedServices())
            std::cout << pid << " " << name << '\n';
        return 0;
    }
    if (argc == 3)
        return fixture(argv[2], argv[1]);
    eventTimestamps();
    networkEvents();
    interfaces();
    lifecycle();
    offlinePipe(false);
    offlinePipe(true);
    offlinePipe(true, true);
    scheduledFailures();
    recovery();
}
