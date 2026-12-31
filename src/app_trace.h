#pragma once
#include <array>
#include <cstdint>
#include <memory>
#include <map>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace quota {
// Reserved keys cannot collide with Windows executable basenames.
inline constexpr char hotspotKey[] = ":hotspot";
inline constexpr char hotspotLocalKey[] = ":hotspot-local";
struct AppFlow {
    std::string app, local, remote;
    std::uint64_t received = 0, sent = 0;
    std::int64_t minuteUtc = 0; // Unix seconds, derived from the ETW event, not the GUI timer.
    std::int64_t secondUtc = 0; // Zero for older, minute-only collectors.
};

struct AppBatch {
    std::vector<AppFlow> flows;
    std::uint64_t lost = 0, unknown = 0; // Lost events and bytes included in unnamed flows, respectively.
    std::uint64_t lostBuffers = 0;
    unsigned long error = 0;               // Win32 error, retained until the next start.
    bool unexpectedExit = false;          // One drain only, unlike the retained error.
    bool running = false, waiting = false; // Waiting for a usable address on the selected adapter.
};

// Monotonic milliseconds. Only a confirmed process exit arms recovery.
// A failed relaunch may be transient while Task Scheduler releases its instance.
struct CollectorRecovery {
    unsigned attempts = 0;
    std::uint64_t due = 0, stable = 0;
    bool reported = false;

    bool take(std::uint64_t now) {
        if (!due || now < due)
            return false;
        due = 0;
        ++attempts;
        return true;
    }
    bool observe(std::uint64_t now, const AppBatch& batch, bool manual);
};

class AppCollector {
public:
    AppCollector();
    ~AppCollector();
    AppCollector(const AppCollector&) = delete;
    AppCollector& operator=(const AppCollector&) = delete;

    // Called from one owner thread. Only an explicit elevated start can show UAC.
    void start(const std::string& adapterGuid, bool elevate, bool scheduled = false, bool matchingHelper = false);
    void stop();
    AppBatch drain();

private:
    struct State;
    std::unique_ptr<State> state;
};

int runAppTraceHelper(std::wstring_view argument);
int runScheduledCollector(std::wstring_view argument);

// Platform-independent representation of Microsoft-Windows-Kernel-Network v0.
namespace app_trace_detail {
// Only running services with a dedicated process are attributed.
using Services = std::map<unsigned long, std::string>;
Services dedicatedServices();
using Address = std::array<std::uint8_t, 16>; // IPv4 addresses use the IPv4-mapped prefix.
struct Packet {
    Address source{}, destination{};
    std::uint32_t pid = 0, bytes = 0;
    bool received = false;
};
enum class Result { Ignored, Invalid, Data };
std::int64_t eventMinute(std::uint64_t fileTime);
Result decode(unsigned id, unsigned version, std::span<const std::uint8_t> data, Packet& out);
bool selectEndpoints(Packet& packet, std::span<const Address> selected, std::span<const Address> other);
} // namespace app_trace_detail
} // namespace quota
