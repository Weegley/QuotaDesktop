#include "app_trace.h"
#include <windows.h>
#include <algorithm>
#include <cassert>
#include <cstring>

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
int fixture(std::string_view arg) {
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
    // Fixed wire prefix: received, sent, lost, lost buffers, local and remote
    // addresses, UTC minute and an idle flag. The UTF-8 basename, when known, follows.
    std::array<std::uint8_t, 81> wire{21};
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
    std::copy_n("test.exe", 8, wire.begin() + 73);
    assert(WriteFile(pipe, wire.data(), DWORD(wire.size()), &written, nullptr) && written == wire.size());
    CloseHandle(pipe);
    return ERROR_SUCCESS;
}

void offlinePipe() {
    AppCollector collector;
    collector.start(testGuid, false);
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
    assert(batch.flows.front().app == "test.exe" && !batch.unknown);
    assert(collector.drain().flows.empty());
    collector.start(idleGuid, false);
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
    assert(runAppTraceHelper(L"1.\\\\.\\pipe\\other") == ERROR_INVALID_PARAMETER);
    constexpr auto pair = L".{01234567-89AB-CDEF-0123-456789ABCDEF}.{01234567-89AB-CDEF-0123-456789ABCDEF}";
    assert(runAppTraceHelper(L"0" + std::wstring(pair)) == ERROR_INVALID_PARAMETER);
    assert(runAppTraceHelper(L"4294967296" + std::wstring(pair)) == ERROR_INVALID_PARAMETER);
    assert(runAppTraceHelper(std::to_wstring(GetCurrentProcessId()) + pair) == ERROR_INVALID_PARAMETER);
    assert(runAppTraceHelper(L"1" + std::wstring(pair) + L"x") == ERROR_INVALID_PARAMETER);
}
} // namespace

int main(int argc, char** argv) {
    if (argc == 3 && std::string_view(argv[1]) == "--app-trace-helper")
        return fixture(argv[2]);
    eventTimestamps();
    networkEvents();
    interfaces();
    lifecycle();
    offlinePipe();
}
