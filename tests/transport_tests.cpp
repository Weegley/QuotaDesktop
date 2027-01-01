#include <winsock2.h>
#include <ws2tcpip.h>
#include <iphlpapi.h>
#include <windns.h>
#include <ipifcons.h>
#include <objbase.h>
#include <wlanapi.h>
#include "platform.h"
#include "app_usage.h"

#include <algorithm>
#include <atomic>
#include <charconv>
#include <cctype>
#include <iostream>
#include <future>
#include <deque>
#include <stdexcept>
#include <string_view>
#include <thread>

namespace quota {
std::vector<std::wstring> (*testSsids)(const std::string&) = nullptr;
decltype(&DnsQueryEx) testDnsQuery = nullptr;
int testReceiveTimeoutMs = 0;
void testWifiEvent(WLAN_NOTIFICATION_DATA& event);
std::string reachableMac(const MIB_IPNET_ROW2& row, const MIB_IPFORWARD_ROW2& route);
std::string workstationName(std::string_view packet, unsigned transaction);
} // namespace quota

namespace {

void require(bool condition, const std::string& why) {
    if (!condition)
        throw std::runtime_error(why);
}

void testDeviceMacs() {
    MIB_IPNET_ROW2 row{};
    MIB_IPFORWARD_ROW2 route{};
    row.InterfaceLuid.Value = route.InterfaceLuid.Value = 42;
    route.NextHop.si_family = AF_INET;
    row.State = NlnsReachable;
    row.PhysicalAddressLength = 6;
    const BYTE bytes[] = {0x02, 0xab, 0x01, 0x3f, 0xcd, 0xff};
    std::copy_n(bytes, 6, row.PhysicalAddress);
    require(quota::reachableMac(row, route) == "02:AB:01:3F:CD:FF", "direct neighbor MAC");
    route.NextHop.Ipv4.sin_addr.s_addr = htonl(0xc0000201);
    require(quota::reachableMac(row, route).empty(), "routed neighbor");
    route.NextHop.Ipv4.sin_addr.s_addr = 0;
    ++route.InterfaceLuid.Value;
    require(quota::reachableMac(row, route).empty(), "wrong interface");
    route.InterfaceLuid = row.InterfaceLuid;
    for (auto state : {NlnsIncomplete, NlnsUnreachable, NlnsStale, NlnsProbe, NlnsDelay}) {
        row.State = state;
        require(quota::reachableMac(row, route).empty(), "unconfirmed neighbor");
    }
    row.State = NlnsReachable;
    row.IsUnreachable = TRUE;
    require(quota::reachableMac(row, route).empty(), "unreachable flag");
    row.IsUnreachable = FALSE;
    row.PhysicalAddressLength = 8;
    require(quota::reachableMac(row, route).empty(), "invalid MAC length");
    row.PhysicalAddressLength = 6;
    row.PhysicalAddress[0] = 1;
    require(quota::reachableMac(row, route).empty(), "multicast MAC");
    std::fill_n(row.PhysicalAddress, 6, BYTE{0});
    require(quota::reachableMac(row, route).empty(), "zero MAC");
    require(quota::deviceMacs("127.0.0.1", {}).empty(), "empty device list");
}

struct Winsock {
    Winsock() {
        WSADATA data{};
        require(WSAStartup(MAKEWORD(2, 2), &data) == 0, "WSAStartup");
    }
    ~Winsock() { WSACleanup(); }
};

struct Socket {
    SOCKET value = INVALID_SOCKET;
    ~Socket() {
        if (value != INVALID_SOCKET)
            closesocket(value);
    }
};

bool sendAll(SOCKET socket, std::string_view bytes) {
    while (!bytes.empty()) {
        int n = send(socket, bytes.data(), static_cast<int>(bytes.size()), 0);
        if (n <= 0)
            return false;
        bytes.remove_prefix(n);
    }
    return true;
}

std::string readMessage(SOCKET socket) {
    std::string message;
    char buf[2048];
    std::size_t expected = std::string::npos;
    while (message.size() < expected && message.size() < 16384) {
        int n = recv(socket, buf, sizeof(buf), 0);
        if (n <= 0)
            return {};
        message.append(buf, n);
        auto boundary = message.find("\r\n\r\n");
        if (expected != std::string::npos || boundary == std::string::npos)
            continue;
        expected = boundary + 4;
        auto headers = message.substr(0, boundary);
        std::transform(headers.begin(), headers.end(), headers.begin(),
                       [](unsigned char c) { return char(std::tolower(c)); });
        constexpr std::string_view field = "\r\ncontent-length:";
        auto length = headers.find(field);
        if (length != std::string::npos) {
            auto pos = headers.find_first_not_of(" \t", length + field.size());
            if (pos == std::string::npos)
                return {};
            std::size_t body = 0;
            if (std::from_chars(headers.data() + pos, headers.data() + headers.size(), body).ec != std::errc{} ||
                body > 8192)
                return {};
            expected += body;
        }
        if (headers.find("\r\nexpect: 100-continue") != std::string::npos)
            sendAll(socket, "HTTP/1.1 100 Continue\r\n\r\n");
    }
    return message.size() == expected ? message : std::string{};
}

class Loopback {
    Socket server{socket(AF_INET, SOCK_STREAM, IPPROTO_TCP)};
    std::atomic<unsigned> received{}, mutations{}, resets{};
    std::atomic_bool another{true};
    std::atomic<int> stalls{};
    std::deque<Socket> stalled;
    bool connected = false;
    std::string port;
    std::jthread worker;

    void reply(Socket& peer, bool reused = false) {
        const auto socket = peer.value;
        DWORD timeout = 2500;
        setsockopt(socket, SOL_SOCKET, SO_RCVTIMEO, reinterpret_cast<const char*>(&timeout), sizeof(timeout));
        setsockopt(socket, SOL_SOCKET, SO_SNDTIMEO, reinterpret_cast<const char*>(&timeout), sizeof(timeout));
        const auto input = readMessage(socket);
        if (input.empty())
            return;
        ++received;
        if (input.starts_with("POST "))
            ++mutations;
        if (int remaining = stalls.load()) {
            if (remaining < 0)
                sendAll(socket, "HTTP/1.1 200 OK\r\nContent-Length: 20\r\n\r\n{");
            stalls = remaining + (remaining < 0 ? 1 : -1);
            // Keep this socket open without blocking acceptance of a fresh connection.
            stalled.emplace_back().value = socket;
            peer.value = INVALID_SOCKET;
            return;
        }
        if (resets) {
            --resets;
            // The request reached the server. Abort before any response, including for POST.
            linger abortive{1, 0};
            setsockopt(socket, SOL_SOCKET, SO_LINGER, reinterpret_cast<const char*>(&abortive), sizeof(abortive));
            return;
        }
        if (!reused && input.starts_with("GET /api/v1/KeepAlive ")) {
            if (sendAll(socket, "HTTP/1.1 200 OK\r\nConnection: keep-alive\r\nContent-Length: 4\r\n\r\nping"))
                reply(peer, true);
            return;
        }
        const bool cookie = input.find("QuotaMock=isolated") != std::string::npos;
        std::string status = "200 OK";
        std::string headers;
        std::string body;
        const std::string device =
            R"({"id":90000000001299,"ipAddress":"127.0.0.1","status":0,"remainingTimeSec":2700,"logoutTime":null,"logonTime":"2026-12-22T02:45:00Z"})";
        if (input.starts_with("GET /api/v1/Ship ")) {
            body = R"({"id":1,"serial":"mock","name":"Test vessel"})";
        } else if (input.starts_with("POST /api/v1/Authentication/Login ") &&
                   input.ends_with(R"({"mock":true})")) {
            headers = "Set-Cookie: QuotaMock=isolated; Path=/api/v1/; HttpOnly\r\n";
            body = "true";
        } else if (input.starts_with("POST /api/v1/Authentication/Login ") &&
                   input.find(R"("username":"crew@example.invalid")") != std::string::npos) {
            status = "204 No Content";
            headers = "Set-Cookie: QuotaMock=isolated; Path=/api/v1/; HttpOnly\r\n";
        } else if (input.starts_with("GET /api/v1/Authentication/IsLoggedIn ")) {
            body = cookie ? "true" : "false";
        } else if (cookie && input.starts_with("GET /api/v1/Account/AccountInfo ")) {
            body = R"({"email":"crew@example.invalid","username":"crew"})";
        } else if (cookie && input.starts_with("GET /api/v1/Internet/Login/IsLoggedIn ")) {
            body = connected ? "true" : "false";
        } else if (cookie && input.starts_with("GET /api/v1/Internet/Login/IsSomeoneLoggedIn ")) {
            if (!another && !connected)
                body = "false";
            else
                body = std::string(R"({"loginInfo":)") + device + R"(,"userInfo":{"email":")" +
                       (another ? "other" : "crew") + R"(@example.invalid"}})";
        } else if (cookie && input.starts_with("GET /api/v1/Internet/Login/Active ")) {
            body = connected ? "[" + device + "]" : "[]";
        } else if (cookie && input.starts_with("GET /api/v1/Carrier/CurrentCarrier ")) {
            body = R"({"id":25,"description":"Mock link"})";
        } else if (cookie && input.starts_with("GET /api/v1/Carrier/CurrentCarrierId ")) {
            body = "25";
        } else if (cookie && input.starts_with("GET /api/v1/Internet/Traffic/Me/DailyUsage ")) {
            body = R"({"carrierUsage":{"25":[]}})";
        } else if (cookie && input.starts_with("GET /api/v1/Internet/Quota/Overview ")) {
            body =
                R"({"maxNumberOfDevices":2,"mbQuotaEnabled":true,"timeQuotaEnabled":false,"quotaCurrency":"USD"})";
        } else if (cookie && input.starts_with("GET /api/v1/Internet/Quota/Carrier?carrierId=25 ")) {
            body =
                R"({"carrierId":25,"freeQuota":500,"periodDetails":{"periodStart":"2026-12-22T00:00:00Z","currentTime":"2026-12-22T03:00:00Z","periodEnd":"2026-12-23T00:00:00Z"}})";
        } else if (cookie && input.starts_with("GET /api/v1/Internet/Traffic/Me/Quota?methodId=25 ")) {
            body = R"({"carrierId":25,"freeQuotaUsed":12.25,"userBalance":0})";
        } else if (cookie && input.starts_with("POST /api/v1/Internet/Login ") &&
                   input.ends_with(R"({"ipAddress":""})") && !another && !connected) {
            connected = true;
            body = "true";
        } else if (cookie && input.starts_with("POST /api/v1/Internet/Login/Renew ") &&
                   input.ends_with(R"({"ipAddress":"127.0.0.1"})") && connected && !another) {
            body = "true";
        } else if (cookie && input.starts_with("POST /api/v1/Internet/Login/Logout?ipAddress=127.0.0.1 ") &&
                   connected && !another) {
            connected = false;
            body = "true";
        } else if (cookie && input.starts_with("POST /api/v1/Authentication/Logout ")) {
            status = "204 No Content";
        } else if (input.starts_with("GET /api/v1/Redirect ")) {
            status = "302 Found";
            headers = "Location: " + origin() + "/api/v1/Ship\r\n";
        } else if (input.starts_with("GET /api/v1/NoContent ")) {
            status = "204 No Content";
        } else if (input.starts_with("GET /api/v1/CheckReuse ")) {
            body = reused ? "reused" : "new";
        } else {
            status = "400 Bad Request";
        }
        std::string response = "HTTP/1.1 " + status + "\r\nConnection: close\r\n" + headers;
        if (status != "204 No Content")
            response += "Content-Length: " + std::to_string(body.size()) + "\r\n";
        response += "\r\n" + body;
        sendAll(socket, response);
        shutdown(socket, SD_SEND);
    }

public:
    Loopback() {
        require(server.value != INVALID_SOCKET, "socket");
        BOOL exclusive = TRUE;
        require(setsockopt(server.value, SOL_SOCKET, SO_EXCLUSIVEADDRUSE,
                           reinterpret_cast<const char*>(&exclusive), sizeof(exclusive)) == 0,
                "exclusive bind");
        sockaddr_in local{};
        local.sin_family = AF_INET;
        local.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        require(bind(server.value, reinterpret_cast<sockaddr*>(&local), sizeof(local)) == 0, "loopback bind");
        int len = sizeof(local);
        require(getsockname(server.value, reinterpret_cast<sockaddr*>(&local), &len) == 0, "getsockname");
        port = std::to_string(ntohs(local.sin_port));
        require(listen(server.value, SOMAXCONN) == 0, "listen");
        // The worker is destroyed before the socket. select bounds shutdown
        // latency even when the client rejects the request before connecting.
        worker = std::jthread([this](std::stop_token stop) {
            while (!stop.stop_requested()) {
                fd_set readSet;
                FD_ZERO(&readSet);
                FD_SET(server.value, &readSet);
                timeval wait{0, 100000};
                if (select(0, &readSet, nullptr, nullptr, &wait) <= 0)
                    continue;
                Socket peer{accept(server.value, nullptr, nullptr)};
                if (peer.value != INVALID_SOCKET)
                    reply(peer);
            }
        });
    }

    std::string origin(bool dns = false) const {
        return std::string(dns ? "http://localhost:" : "http://127.0.0.1:") + port;
    }
    unsigned count() const { return received.load(); }
    unsigned posts() const { return mutations.load(); }
    void stallNext(int count, bool body = false) { stalls = body ? -count : count; }
    void resetNext(unsigned count) { resets = count; }
    void freeLocalAddress() { another = false; }
};

void prepare(quota::Client& client) {
    bool ok = client.prepare();
    require(ok, "prepare failed: " + client.error());
    require(client.serverIp() == "127.0.0.1" && client.localIp() == "127.0.0.1", "not loopback");
}

void expect(quota::Client& client, const std::string& resource, int code, const std::string& result,
            const std::string& data = {}) {
    auto response = client.request(data.empty() ? "GET" : "POST", "/api/v1/" + resource, data);
    require(response.status == code && response.body == result,
            resource + ": HTTP " + std::to_string(response.status) + ", " + client.error());
}

constexpr auto usagePath = "/api/v1/Internet/Traffic/Me/Quota?methodId=25";

void exerciseQuotaTimeouts(bool disable, int scenario) {
    Loopback server;
    quota::Client client(server.origin(), {}, {}, disable);
    prepare(client);
    expect(client, "Authentication/Login", 200, "true", R"({"mock":true})");
    if (scenario >= 3) {
        constexpr auto daily = "/api/v1/Internet/Traffic/Me/DailyUsage";
        auto reader = client.historyReader();
        require(reader && !reader->prepare() && !reader->request("POST", daily, "{}").status, "read-only reader");
        const bool body = scenario == 4;
        const auto before = server.count();
        server.stallNext(1, body);
        auto history = std::async(std::launch::async, [&] { return reader->request("GET", daily); });
        for (int i = 0; i < 200 && server.count() == before; ++i)
            Sleep(5);
        require(server.count() == before + 1, "daily request did not start");
        expect(client, "Authentication/IsLoggedIn", 200, "true");
        expect(client, "Internet/Traffic/Me/Quota?methodId=25", 200,
               R"({"carrierId":25,"freeQuotaUsed":12.25,"userBalance":0})");
        require(history.wait_for(std::chrono::milliseconds(0)) != std::future_status::ready,
                "background daily request blocked main session");
        auto recovered = history.get();
        require(recovered.status == 200 && recovered.body == R"({"carrierUsage":{"25":[]}})" &&
                server.count() == before + 4, "daily retry or shared cookie");
        server.stallNext(2, body);
        auto failed = reader->request("GET", daily);
        require(failed.timedOut && !failed.status && server.count() == before + 6, "daily retry budget");
        client.clearCookies();
        require(!reader->historyValid() && !reader->request("GET", daily).status && server.count() == before + 6,
                "history reader used after logout");
        return;
    }
    if (scenario < 2) {
        const bool body = scenario == 1;
        std::string events;
        auto log = [&](const std::string& line) { events += line + '\n'; };
        auto before = server.count();
        server.stallNext(1, body);
        auto result = client.request("GET", usagePath, {}, {}, log);
        require(result.status == 200 && !result.timedOut && result.body.starts_with(R"({"carrierId":25)") &&
                server.count() == before + 2 && client.error().empty() &&
                events.find(std::string("phase=") + (body ? "read" : "receive") +
                        " error=12002 retry=1 cookies=retained") != std::string::npos &&
                events.find("retry_result=200") != std::string::npos,
                "quota timeout recovery: " + events + client.error());

        before = server.count();
        events.clear();
        server.stallNext(2, body);
        result = client.request("GET", usagePath, {}, {}, log);
        require(!result.status && result.timedOut && result.body.empty() && server.count() == before + 2 &&
                events.find("error=12002 retry=0") != std::string::npos &&
                client.error() == "WinHTTP error 12002", "quota timeout retry budget: " + events);
        expect(client, "Authentication/IsLoggedIn", 200, "true");
        return;
    }
    bool cancelled = false;
    auto before = server.count();
    server.stallNext(1);
    auto result = client.request("GET", usagePath, {}, [&] { return cancelled; },
                                 [&](const auto&) { cancelled = true; });
    require(cancelled && !result.status && !result.timedOut && server.count() == before + 1,
            "cancel/wake should suppress retry");
    before = server.count();
    server.stallNext(1);
    result = client.request("GET", "/api/v1/Ship", {});
    require(!result.status && server.count() == before + 1, "unrelated timeout retried");
    const auto posts = server.posts();
    server.stallNext(1);
    result = client.request("POST", usagePath, "{}");
    require(!result.status && server.posts() == posts + 1, "POST replayed after timeout");
}

void exerciseRecovery(Loopback& server) {
    for (bool disable : {false, true}) {
        quota::Client client(server.origin(), {}, {}, disable);
        prepare(client);
        expect(client, "KeepAlive", 200, "ping");
        expect(client, "CheckReuse", 200, disable ? "new" : "reused");
        expect(client, "Authentication/Login", 200, "true", R"({"mock":true})");
        const auto posts = server.posts();
        client.setDisableKeepAlive(!disable);
        expect(client, "KeepAlive", 200, "ping");
        expect(client, "CheckReuse", 200, disable ? "reused" : "new");
        expect(client, "Authentication/IsLoggedIn", 200, "true");
        client.setDisableKeepAlive(disable);
        std::string events;
        auto log = [&](const std::string& line) { events += line + '\n'; };
        auto before = server.count();
        server.resetNext(1);
        auto r = client.request("GET", "/api/v1/Authentication/IsLoggedIn", {}, {}, log);
        require(r.status == 200 && r.body == "true" && server.count() == before + 2 && server.posts() == posts &&
                    events.find("error=12030 retry=1 cookies=retained") != std::string::npos &&
                    events.find("retry_result=200") != std::string::npos && client.error().empty(),
                "GET retry or cookie retention failed: " + events + client.error());

        before = server.count();
        events.clear();
        server.resetNext(2);
        r = client.request("GET", "/api/v1/Ship", {}, {}, log);
        require(!r.status && server.count() == before + 2 && client.error() == "WinHTTP error 12030" &&
                    events.find("retry_result=0") != std::string::npos,
                "GET exceeded retry budget or hid failure: " + events);
        prepare(client);
        expect(client, "Authentication/IsLoggedIn", 200, "true");

        before = server.count();
        events.clear();
        server.resetNext(1);
        r = client.request("POST", "/api/v1/Internet/Login/Renew?token=private", "secret", {}, log);
        require(!r.status && server.count() == before + 1 && server.posts() == posts + 1 &&
                    events.find("error=12030 retry=0") != std::string::npos &&
                    events.find("private") == std::string::npos && events.find("secret") == std::string::npos,
                "POST was replayed or diagnostics exposed request data");
        prepare(client);
        expect(client, "Authentication/IsLoggedIn", 200, "true");

        before = server.count();
        bool cancelled = false;
        server.resetNext(1);
        r = client.request("GET", "/api/v1/Ship", {}, [&] { return cancelled; },
                           [&](const std::string&) { cancelled = true; });
        require(!r.status && cancelled && server.count() == before + 1, "retry after cancellation");
    }
}

void wifiEvent(const std::string& id, DWORD code, DWORD reason, std::string_view ssid = {}) {
    WLAN_NOTIFICATION_DATA event{};
    require(SUCCEEDED(CLSIDFromString(std::wstring(id.begin(), id.end()).c_str(), &event.InterfaceGuid)),
            "synthetic adapter");
    WLAN_CONNECTION_NOTIFICATION_DATA data{};
    data.wlanReasonCode = reason;
    require(ssid.size() <= DOT11_SSID_MAX_LENGTH, "synthetic SSID");
    data.dot11Ssid.uSSIDLength = ULONG(ssid.size());
    std::copy(ssid.begin(), ssid.end(), data.dot11Ssid.ucSSID);
    event.NotificationSource = WLAN_NOTIFICATION_SOURCE_ACM;
    event.NotificationCode = code;
    event.dwDataSize = sizeof(data);
    event.pData = &data;
    quota::testWifiEvent(event);
}

void exerciseWifiPause(const std::string& id, std::vector<std::wstring>& names) {
    using quota::wifiPaused;
    const std::string other = "{00000000-0000-0000-0000-000000000001}";
    std::atomic_bool cancelled = false;
    auto resume = [&] { return quota::resumeConnectedWifi(id, "DemoNet", cancelled); };
    auto disconnect = [&] { wifiEvent(id, wlan_notification_acm_disconnected, WLAN_REASON_CODE_USER_CANCELLED); };
    wifiEvent(id, wlan_notification_acm_disconnected, WLAN_REASON_CODE_SUCCESS);
    require(!wifiPaused(id, "DemoNet"), "signal loss should not pause recovery");
    disconnect();
    require(wifiPaused(id, "DemoNet") && !wifiPaused(other, "DemoNet"), "manual disconnect scope");
    wifiEvent(other, wlan_notification_acm_connection_complete, WLAN_REASON_CODE_SUCCESS, "DemoNet");
    wifiEvent(id, wlan_notification_acm_connection_complete, WLAN_REASON_CODE_USER_CANCELLED, "DemoNet");
    wifiEvent(id, wlan_notification_acm_connection_complete, WLAN_REASON_CODE_SUCCESS);
    wifiEvent(id, wlan_notification_acm_connection_complete, WLAN_REASON_CODE_SUCCESS, "demonet");
    require(wifiPaused(id, "DemoNet") && !wifiPaused(id, "demonet"), "only the joined SSID may resume");
    names = {L"Other"};
    require(!resume() && wifiPaused(id, "DemoNet"), "wrong current network");
    names = {L"DemoNet", L"Other"};
    require(!resume() && wifiPaused(id, "DemoNet"), "ambiguous current network");
    names = {L"DemoNet"};
    cancelled = true;
    require(!resume() && wifiPaused(id, "DemoNet"), "cancelled profile resumed");
    cancelled = false;
    auto saved = quota::testSsids;
    quota::testSsids = [](const std::string& adapter) {
        wifiEvent(adapter, wlan_notification_acm_disconnected, WLAN_REASON_CODE_USER_CANCELLED);
        return std::vector<std::wstring>{L"DemoNet"};
    };
    require(!resume() && wifiPaused(id, "DemoNet"), "new disconnect during SSID verification");
    quota::testSsids = saved;
    require(resume() && !wifiPaused(id, "DemoNet") && wifiPaused(id, "Other"), "verified rejoin");
    disconnect();
    wifiEvent(id, wlan_notification_acm_connection_complete, WLAN_REASON_CODE_SUCCESS, "DemoNet");
    require(!wifiPaused(id, "DemoNet") && wifiPaused(id, "Other"), "rejoin without an active session");
    disconnect();
    quota::resumeWifi(id, "Other");
    require(wifiPaused(id, "DemoNet") && !wifiPaused(id, "Other"), "explicit resume scope");
    quota::resumeWifi(id, "DemoNet"); // Reset synthetic state between stress iterations.
}

void exerciseDestinationDns(const std::string& adapter) {
    GUID guid{};
    NET_LUID luid{};
    static NET_IFINDEX expected;
    require(SUCCEEDED(CLSIDFromString(std::wstring(adapter.begin(), adapter.end()).c_str(), &guid)) &&
                ConvertInterfaceGuidToLuid(&guid, &luid) == NO_ERROR &&
                ConvertInterfaceLuidToIndex(&luid, &expected) == NO_ERROR && expected,
            "DNS fixture interface");
    static unsigned a, aaaa;
    a = aaaa = 0;
    // Exercise the real request and completion paths without querying an external DNS server.
    quota::testDnsQuery = [](PDNS_QUERY_REQUEST query, PDNS_QUERY_RESULT result,
                             PDNS_QUERY_CANCEL) -> DNS_STATUS {
        if (query->InterfaceIndex != expected || query->pDnsServerList ||
            (query->QueryType != DNS_TYPE_A && query->QueryType != DNS_TYPE_AAAA))
            return ERROR_INVALID_PARAMETER;
        const bool v4 = query->QueryType == DNS_TYPE_A;
        const std::wstring_view host(query->QueryName);
        ++(v4 ? a : aaaa);
        if ((v4 && host != L"dual.test" && host != L"ipv4.test") || (!v4 && host == L"ipv4.test"))
            return DNS_INFO_NO_RECORDS;
        DNS_RECORDW record{};
        record.pName = const_cast<PWSTR>(query->QueryName);
        record.wType = query->QueryType;
        record.Flags.S.Section = DnsSectionAnswer;
        record.dwTtl = 60;
        if (v4) {
            record.wDataLength = sizeof(record.Data.A);
            InetPtonA(AF_INET, "192.0.2.10", &record.Data.A.IpAddress);
        } else {
            record.wDataLength = sizeof(record.Data.AAAA);
            InetPtonA(AF_INET6, host == L"mapped.test" ? "::ffff:192.0.2.11" : "2001:db8::10",
                      &record.Data.AAAA.Ip6Address);
        }
        result->pQueryRecords = DnsRecordCopyEx(&record, DnsCharSetUnicode, DnsCharSetUnicode);
        return result->pQueryRecords ? ERROR_SUCCESS : ERROR_OUTOFMEMORY;
    };
    quota::DestinationDns dns;
    auto rules = quota::exclusions("sync.exe@dual.test\n*@DUAL.TEST\n*@ipv6.test\n*@mapped.test\n*@ipv4.test");
    const auto missing = dns.poll(rules, adapter);
    const std::string account(64, 'a');
    auto restricted = quota::exclusions("*@dual.test|accounts=" + account +
        "\n*@dual.test|network={ABABABAB-1111-2222-3333-123456789ABC}");
    quota::DestinationDns scopedDns;
    scopedDns.poll(restricted, adapter);
    require(a == 4 && aaaa == 4, "unmatched scopes do not trigger DNS");
    scopedDns.poll(restricted, adapter, account);
    require(a == 5 && aaaa == 5 && restricted[0].resolved.size() == 2 && restricted[1].resolved.empty(),
            "only the matching rule receives answers");
    scopedDns.poll(restricted, adapter);
    require(restricted[0].resolved.empty(), "no stale answers after account switch");
    quota::testDnsQuery = nullptr;
    require(!missing && a == 5 && aaaa == 5, "one A and AAAA query per distinct name on the selected interface");
    require(rules[0].matches("sync.exe", "192.0.2.10") && rules[0].matches("sync.exe", "2001:db8::10") &&
                rules[0].resolved == rules[1].resolved, "combined A and AAAA answers");
    require(rules[2].matches("app.exe", "2001:db8::10") && !rules[2].matches("app.exe", "192.0.2.10"),
            "AAAA answer survives absent A record");
    require(rules[3].matches("app.exe", "192.0.2.11"), "mapped AAAA matches ETW IPv4 address");
    require(rules[4].matches("app.exe", "192.0.2.10") && !rules[4].matches("app.exe", "2001:db8::10"),
            "A answer survives absent AAAA record");
}

void exercise() {
    static std::string expectedAdapter;
    static std::vector<std::wstring> activeSsids;
    quota::testSsids = [](const std::string& id) {
        require(!expectedAdapter.empty() && id == expectedAdapter, "unexpected SSID lookup");
        return activeSsids;
    };
    Loopback server;
    quota::Client first(server.origin());
    require(first.request("GET", "/api/v1/Ship").status == 0, "request before prepare");
    prepare(first);
    require(first.request("GET", "/api/v1/../other").status == 0, "path traversal");
    require(first.request("GET", "/api/v1/Ship\r\nExtra: true").status == 0, "header injection");
    require(first.request("GET", server.origin()).status == 0, "absolute URL");
    require(first.request("POST", "/other").status == 0, "non-API path");
    quota::Client invalid(server.origin() + "/unexpected");
    require(!invalid.prepare(), "non-origin URL");
    quota::Client wrongAdapter(server.origin(), "missing-interface");
    require(!wrongAdapter.prepare() && wrongAdapter.request("GET", "/api/v1/Ship").status == 0, "wrong adapter");
    require(server.count() == 0, "blocked request left the client");

    auto probe = quota::probeServer(server.origin(), {}, true);
    require(server.count() == 1 && !probe.result.error && probe.result.vessel == "Test vessel" &&
                !probe.result.authenticated && !probe.result.trusted && probe.local == "127.0.0.1" &&
                probe.remote == "127.0.0.1",
            "anonymous probe should be one GET");
    auto wrong = quota::probeServer(server.origin(), "missing-interface", false);
    require(wrong.result.error && server.count() == 1, "wrong adapter must not send probe");
    expect(first, "Ship", 200, R"({"id":1,"serial":"mock","name":"Test vessel"})");
    expect(first, "Authentication/Login", 200, "true", R"({"mock":true})");
    prepare(first);
    expect(first, "Authentication/IsLoggedIn", 200, "true");
    quota::Client second(server.origin());
    prepare(second);
    expect(second, "Authentication/IsLoggedIn", 200, "false");
    expect(first, "Authentication/IsLoggedIn", 200, "true");
    first.clearCookies();
    expect(first, "Authentication/IsLoggedIn", 200, "false");

    unsigned before = server.count();
    expect(first, "Redirect", 302, "");
    require(server.count() == before + 1, "followed redirect");
    expect(first, "NoContent", 204, "");
    quota::Client named(server.origin(true));
    prepare(named);
    expect(named, "Ship", 200, R"({"id":1,"serial":"mock","name":"Test vessel"})");

    // Use Windows' actual loopback GUID for the interface-constrained path.
    // localhost must stay local even if DNS on other interfaces is available.
    const auto network = first.networkId();
    const auto loopback = network.substr(0, network.find('|'));
    require(loopback.size() == 38, "loopback GUID");
    exerciseDestinationDns(loopback);
    quota::Client bound(server.origin(true), loopback);
    prepare(bound);
    require(bound.networkId() == network, "bound network identity");
    expect(bound, "Authentication/Login", 200, "true", R"({"mock":true})");
    prepare(bound);
    expect(bound, "Authentication/IsLoggedIn", 200, "true");
    expect(named, "Authentication/IsLoggedIn", 200, "false");
    bound.clearCookies();
    expect(bound, "Authentication/IsLoggedIn", 200, "false");
    auto boundProbe = quota::probeServer(server.origin(), loopback, false);
    require(!boundProbe.result.error && boundProbe.local == "127.0.0.1" && boundProbe.remote == "127.0.0.1",
            "bound anonymous probe");
    before = server.count();
    quota::Client absent(server.origin(true), "{00000000-0000-0000-0000-000000000000}");
    require(!absent.prepare() && absent.request("POST", "/api/v1/Authentication/Login", "{}").status == 0 &&
                server.count() == before,
            "unavailable adapter must not fall back to the default route");

    // No WLAN calls. Verify exact SSID matching, including route changes
    // between prepare and a request carrying synthetic credentials.
    expectedAdapter = loopback;
    exerciseWifiPause(loopback, activeSsids);
    quota::Client wifi(server.origin(), loopback, "DemoNet");
    for (const auto& names : std::vector<std::vector<std::wstring>>{{},
                                                                    {L""},
                                                                    {L"demonet"},
                                                                    {L"DemoNet "},
                                                                    {L"DemoNet", L"Other"},
                                                                    {std::wstring(L"DemoNet\0Other", 13)}}) {
        activeSsids = names;
        require(!wifi.prepare() && wifi.request("GET", "/api/v1/Ship").status == 0, "unverified SSID");
    }
    activeSsids = {L"DemoNet"};
    prepare(wifi);
    require(wifi.networkId().ends_with("|DemoNet"), "SSID in network identity");
    activeSsids = {L"Other"};
    require(wifi.request("POST", "/api/v1/Authentication/Login", "{}").status == 0 && server.count() == before,
            "changed SSID must block request");
    activeSsids = {L"DemoNet"};
    prepare(wifi);
    expect(wifi, "Authentication/Login", 200, "true", R"({"mock":true})");
    before = server.count();
    server.resetNext(1);
    auto changed = wifi.request("GET", "/api/v1/Ship", {}, {},
                                [&](const std::string&) { activeSsids = {L"Other"}; });
    require(!changed.status && server.count() == before + 1, "changed SSID must block retry");
    activeSsids = {L"DemoNet"};
    prepare(wifi);
    expect(wifi, "Authentication/IsLoggedIn", 200, "false");
    before = server.count();
    quota::testReceiveTimeoutMs = 250;
    server.stallNext(1);
    changed = wifi.request("GET", usagePath, {}, {}, [&](const std::string&) { activeSsids = {L"Other"}; });
    quota::testReceiveTimeoutMs = 0;
    require(!changed.status && !changed.timedOut && server.count() == before + 1,
            "changed SSID must invalidate ownership and block quota retry");
    activeSsids = {L"Сеть"};
    quota::Client utf8Wifi(server.origin(), loopback, "Сеть");
    prepare(utf8Wifi);
    expect(utf8Wifi, "NoContent", 204, "");
    expectedAdapter.clear();
    exerciseRecovery(server);

    // Real WinHTTP and cookie storage, synthetic portal and credentials.
    quota::Core core;
    quota::Client client(server.origin(), loopback);
    quota::Request req;
    req.trustedShip = probe.result.shipKey;
    req.username = "crew@example.invalid";
    req.password = "mock";
    req.options.autoConnect = true;
    auto attempt = [&](quota::Action a) {
        prepare(client);
        req.localIp = client.localIp();
        req.action = a;
        auto result = core.run(req, [&](auto& m, auto& p, auto& body) { return client.request(m, p, body); });
        req.paused = result.paused;
        req.loggedOut = result.loggedOut;
        return result;
    };
    using quota::Action;
    unsigned start = server.posts();
    auto loggedIn = attempt(Action::Login);
    require(loggedIn.authenticated && loggedIn.foreign && loggedIn.used == 12.25, "HTTP 204 + foreign session");
    for (auto a : {Action::Refresh, Action::Connect, Action::Renew, Action::Disconnect}) {
        auto s = attempt(a);
        require(!s.connected && s.ownerKnown && s.foreign && server.posts() == start + 1,
                "foreign account changed");
    }
    server.freeLocalAddress();
    auto online = attempt(Action::Connect);
    require(online.connected && online.sessionId == 90000000001299 && server.posts() == start + 2,
            "loopback connect");
    // Reproduce the affected workstation: the next poll loses its first GET Ship.
    req.options.autoLogin = true;
    req.options.remember = true;
    server.resetNext(1);
    auto recovered = attempt(Action::Refresh);
    require(!recovered.error && recovered.authenticated && recovered.ownerKnown && recovered.connected &&
                recovered.sessionId == online.sessionId && server.posts() == start + 2,
            "GET Ship recovery must preserve the account and internet session without another login");
    req.deviceId = online.sessionId;
    require(!attempt(Action::Renew).error && server.posts() == start + 3, "loopback renewal");
    auto paused = attempt(Action::Disconnect);
    require(!paused.connected && paused.paused && server.posts() == start + 4, "loopback disconnect");
    req.disconnectOnLogout = false;
    require(attempt(Action::Logout).loggedOut && server.posts() == start + 5, "loopback logout");
}

} // namespace

int main(int argc, char** argv) {
    try {
        Winsock winsock;
        if (argc == 2 && std::string_view(argv[1]) == "--daily-slow") {
            // Exercise the production receive timeout, outside the short CI suite.
            Loopback server;
            quota::Client client(server.origin());
            prepare(client);
            expect(client, "Authentication/Login", 200, "true", R"({"mock":true})");
            auto reader = client.historyReader();
            require(bool(reader), "missing history reader");
            const auto before = server.count();
            server.stallNext(1);
            const auto start = GetTickCount64();
            auto result = reader->request("GET", "/api/v1/Internet/Traffic/Me/DailyUsage");
            const auto elapsed = GetTickCount64() - start;
            std::cout << "DailyUsage elapsed ms=" << elapsed << " HTTP=" << result.status << std::endl;
            require(elapsed >= 29000 && result.status == 200 && server.count() == before + 2,
                    "production daily timeout or retry");
            return 0;
        }
        if (argc == 2 && std::string_view(argv[1]) == "--quota-timeouts") {
            // WinHTTP may round a short timeout up to several seconds. Isolate
            // independent cases on their own ports and keep real socket I/O.
            quota::testReceiveTimeoutMs = 250;
            std::vector<std::future<void>> cases;
            for (bool disable : {false, true})
                for (int scenario = 0; scenario < 5; ++scenario)
                    cases.push_back(std::async(std::launch::async, exerciseQuotaTimeouts, disable, scenario));
            for (auto& result : cases)
                result.get();
            return 0;
        }
        testDeviceMacs();
        using quota::hiddenAdapter;
        require(!quota::localComputerName().empty(), "local NetBIOS name");
        // Synthetic node status response with an active group and a workstation.
        std::string status(12, '\0');
        status[1] = 7;
        status[2] = '\x84';
        status[7] = 1;
        status += std::string("\x20") + "CK" + std::string(30, 'A');
        status.append("\0\0\x21\0\1\0\0\0\0\0\x25\x02", 12);
        status += "WORKGROUP      ";
        status.append("\0\x84\0", 3);
        status += "CAPTAIN-PC     ";
        status.append("\0\x04\0", 3);
        require(quota::workstationName(status, 7) == "CAPTAIN-PC", "unique active workstation");
        require(quota::workstationName(status, 8).empty(), "wrong name request");
        for (size_t length = 0; length < status.size(); ++length)
            require(quota::workstationName(std::string_view(status).substr(0, length), 7).empty(),
                    "short response");
        status[status.size() - 3] = 32;
        require(quota::workstationName(status, 7).empty(), "skip service and group names");
        require(quota::physicalDriver(0x84) && quota::physicalDriver(0x4), "physical network drivers");
        require(!quota::physicalDriver(0x81) && !quota::physicalDriver(0x2) && !quota::physicalDriver(0),
                "virtual or unknown drivers");
        require(!quota::physicalDriver(0xc) && !quota::physicalDriver(0x5), "hidden and virtual interfaces");
        require(hiddenAdapter(IF_TYPE_ETHERNET_CSMACD, "Ethernet 2", "VMware Virtual Ethernet Adapter for VMnet8"),
                "VMware");
        require(hiddenAdapter(IF_TYPE_ETHERNET_CSMACD, "VPN - VPN Client", ""), "VPN client");
        require(hiddenAdapter(IF_TYPE_ETHERNET_CSMACD, "Ethernet 3", "WireSock Virtual Adapter"), "WireSock");
        require(hiddenAdapter(IF_TYPE_TUNNEL, "Tunnel", ""), "tunnel");
        require(!hiddenAdapter(IF_TYPE_IEEE80211, "WiFi", "Intel Wi-Fi 7"), "Wi-Fi");
        require(!hiddenAdapter(IF_TYPE_ETHERNET_CSMACD, "Ethernet", "Realtek PCIe"), "Ethernet");
        {
            quota::DestinationDns dns;
            auto rules = quota::exclusions("sync.exe@dualog.pc\nother.exe@DUALOG.PC\n*@192.0.2.1");
            rules[0].resolved = {"192.0.2.20"};
            require(dns.poll(rules, "") == 1 && rules[0].resolved.empty() &&
                    rules[2].matches("sync.exe", "192.0.2.1"), "unbound DNS must not use the default route");
            if (argc == 4 && std::string_view(argv[1]) == "--check-destination") {
                const std::string binding = argv[2];
                const auto deadline = GetTickCount64() + 5000;
                do {
                    dns.poll(rules, binding);
                    if (rules[0].matches("sync.exe", argv[3]))
                        break;
                    Sleep(50);
                } while (GetTickCount64() < deadline);
                require(rules[0].matches("sync.exe", argv[3]) && rules[1].matches("other.exe", argv[3]),
                        "bound DNS answer mismatch");
                require(!rules[0].matches("other.exe", argv[3]), "name is scoped to the executable");
                require(dns.poll(rules, "invalid") == 1 && rules[0].resolved.empty() && rules[1].resolved.empty(),
                        "stale address after adapter change");
                std::cout << "Bound DNS matched both rules and cleared on adapter change\n";
                return 0;
            }
        }
        if (argc == 2 && std::string_view(argv[1]) == "--list-adapters") {
            for (const auto& adapter : quota::adapters())
                std::cout << adapter.name << '\n';
            return 0;
        }
        if (argc == 4 && std::string_view(argv[1]) == "--check-ssid") {
            for (const auto& adapter : quota::adapters(quota::AdapterQuery::PhysicalWithSsid)) {
                if (adapter.id != argv[2])
                    continue;
                require(adapter.wifi && !adapter.ip.empty(), "Wi-Fi adapter inactive");
                require(!adapter.ssid.empty(), "SSID unavailable");
                require(adapter.ssid == argv[3], "SSID mismatch");
                std::cout << "Connected SSID matches\n";
                return 0;
            }
            throw std::runtime_error("Wi-Fi adapter unavailable");
        }
        exercise();
        if (argc == 2 && std::string_view(argv[1]) == "--stress") {
            Loopback server;
            quota::Client client(server.origin());
            prepare(client);
            auto adapter = client.networkId().substr(0, 38);
            quota::Client bound(server.origin(true), adapter);
            prepare(bound);
            for (const std::string_view phase : {"prepare", "reused", "bound", "fresh", "fresh-bound",
                                                 "async", "cancel", "cookie", "redirect", "dns", "empty", "logout", "new-port"}) {
                for (int batch = 0; batch < 4; ++batch) {
                    const bool newPort = phase == "new-port";
                    for (int i = 0; i < (newPort ? 10 : 50); ++i) {
                        auto get = [](quota::Client& c) {
                            const auto r = c.request("GET", "/api/v1/Ship");
                            require(r.status == 200, "stress GET: " + c.error());
                        };
                        if (newPort) {
                            Loopback temporary;
                            quota::Client other(temporary.origin(true), adapter);
                            prepare(other);
                            get(other);
                        } else if (phase == "cancel") {
                            static bool joined;
                            quota::testSsids = [](const std::string&) {
                                return std::vector<std::wstring>{joined ? L"DemoNet" : L"Other"};
                            };
                            joined = true;
                            quota::Client wifi(server.origin(), adapter, "DemoNet");
                            prepare(wifi);
                            joined = false;
                            require(!wifi.request("GET", "/api/v1/Ship").status, "cancel before send");
                        } else if (phase == "cookie") {
                            client.clearCookies();
                            expect(client, "Authentication/Login", 200, "true", R"({"mock":true})");
                        } else if (phase == "redirect") {
                            expect(client, "Redirect", 302, "");
                        } else if (phase == "empty") {
                            expect(client, "NoContent", 204, "");
                        } else if (phase == "logout") {
                            quota::Client temp(server.origin(), adapter);
                            prepare(temp);
                            expect(temp, "Authentication/Login", 200, "true", R"({"mock":true})");
                            expect(temp, "Authentication/Logout", 204, "", "{}");
                        } else if (phase == "dns") {
                            quota::Client named(server.origin(true));
                            prepare(named);
                            get(named);
                        } else if (phase == "prepare") {
                            prepare(client);
                        } else if (phase == "async") {
                            std::async(std::launch::async, [&] { prepare(bound); get(bound); }).get();
                        } else {
                            auto& c = phase.ends_with("bound") ? bound : client;
                            if (phase.starts_with("fresh"))
                                c.clearCookies();
                            get(c);
                        }
                    }
                    Sleep(250);
                    DWORD handles = 0;
                    require(GetProcessHandleCount(GetCurrentProcess(), &handles), "handle count");
                    std::cout << "phase=" << phase << " batch=" << batch << " handles=" << handles << std::endl;
                }
            }
        }
        std::cout << "Loopback transport tests passed\n";
        return 0;
    } catch (const std::exception& e) {
        std::cerr << e.what() << '\n';
        return 1;
    }
}
