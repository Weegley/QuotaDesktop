#pragma once

#include "core.h"
#include <atomic>
#include <functional>
#include <map>
#include <memory>
#include <string>
#include <vector>

namespace quota {

// All strings crossing this interface are UTF-8. An empty adapter id means
// automatic routing. A non-empty id is the stable Windows interface GUID.
struct Exclusion;
class DestinationDns {
    struct State;
    std::shared_ptr<State> state;
public:
    // Returns the number of distinct names without a usable address.
    size_t poll(std::vector<Exclusion>& rules, const std::string& adapter, const std::string& account = {});
    void reset() { state.reset(); }
};
struct Adapter {
    std::string id, name, ip, ssid;
    bool wifi = false, ethernet = false;
};
std::string localComputerName();
std::string computerNameAt(const std::string& target, const std::string& local, const std::string& binding);
bool physicalDriver(unsigned flags);
bool hiddenAdapter(unsigned type, const std::string& name, const std::string& description);
enum class AdapterQuery { Physical, PhysicalWithSsid };
std::vector<Adapter> adapters(AdapterQuery query = AdapterQuery::Physical);
// Passive IPv4 snapshot. Missing entries have no verified local MAC.
std::map<std::string, std::string> deviceMacs(const std::string& localIp, const std::vector<Device>& devices);
struct WifiProfiles {
    std::vector<std::string> names;
    unsigned long error = 0;
    unsigned skipped = 0;
};
WifiProfiles wifiProfiles(const std::string& adapterId);
std::wstring wifiReconnectProfile(const std::string& adapterId, const std::string& ssid);
bool reconnectWifi(const std::string& adapterId, const std::string& ssid, const std::atomic_bool& cancelled);
// A manual disconnect pauses the adapter. Re-arm only the network that was
// actually joined again, or for which the user explicitly enabled recovery.
void resumeWifi(const std::string& adapterId, const std::string& ssid);
bool resumeConnectedWifi(const std::string& adapterId, const std::string& ssid, const std::atomic_bool& cancelled);
bool wifiPaused(const std::string& adapterId, const std::string& ssid);

// Per-Windows-user DPAPI. The returned ciphertext is safe for INI/JSON.
// Empty input round trips as empty. Other failures throw std::runtime_error.
std::string protect(const std::string& plain);
std::string unprotect(const std::string& encoded);
bool setStartup(bool enabled);

// Anonymous GET /Ship only. Never requests SSID/scan access, cookies or credentials.
struct ProbeResult {
    Snapshot result;
    std::string local, remote;
};
ProbeResult probeServer(const std::string& server, const std::string& adapter, bool russian,
                        bool disableKeepAlive = false,
                        const std::function<void(const std::string&)>& diagnostic = {});

// One instance per active profile on a single worker thread. prepare() must
// succeed before invoking Core::run. A failed preparation blocks requests.
class Client {
public:
    explicit Client(std::string server, std::string adapterId = {}, std::string ssid = {},
                    bool disableKeepAlive = false);
    ~Client();
    Client(Client&&) noexcept;
    Client& operator=(Client&&) noexcept;

    bool prepare();
    // Fork only while idle. The reader has a separate connection and cannot
    // authenticate, change routes or send mutations.
    std::unique_ptr<Client> historyReader();
    bool historyValid() const;
    // Callbacks are synchronous. Diagnostics never contain credentials, URLs or response bodies.
    Response request(const std::string& method, const std::string& path, const std::string& body = {},
                     const std::function<bool()>& cancelled = {},
                     const std::function<void(const std::string&)>& diagnostic = {});
    std::string localIp() const;
    std::string serverIp() const;
    std::string networkId() const;
    bool identified() const;
    std::string error() const;
    void clearCookies();
    void setDisableKeepAlive(bool disable);

private:
    struct Impl;
    std::unique_ptr<Impl> impl;
};

} // namespace quota
