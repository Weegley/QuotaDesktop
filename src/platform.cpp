#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#include <iphlpapi.h>
#include <setupapi.h>
#include <devguid.h>
#include <netcfgx.h>
#include <objbase.h>
#include <wincrypt.h>
#include <winhttp.h>
#include <windns.h>
#include <wlanapi.h>
#include <roapi.h>
#include <winrt/Windows.Foundation.Collections.h>
#include <winrt/Windows.Networking.Connectivity.h>

#include "platform.h"
#include "app_usage.h"
#include <algorithm>
#include <charconv>
#include <map>
#include <mutex>
#include <set>
#include <stdexcept>
#include <utility>

namespace quota {
#ifdef QUOTA_TEST_NO_WLAN
extern std::vector<std::wstring> (*testSsids)(const std::string&);
extern decltype(&DnsQueryEx) testDnsQuery;
extern int testReceiveTimeoutMs;
#endif
namespace {

std::string utf8(const wchar_t* value) {
    if (!value || !*value)
        return {};
    int len = WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, value, -1, nullptr, 0, nullptr, nullptr);
    if (len < 2)
        return {};
    std::string result(len, '\0');
    if (!WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, value, -1, result.data(), len, nullptr, nullptr))
        return {};
    result.pop_back();
    return result;
}

std::string guidText(const GUID& guid) {
    wchar_t text[40]{};
    return StringFromGUID2(guid, text, 40) ? utf8(text) : std::string{};
}

bool adapterGuid(const std::string& id, GUID& guid) {
    return id.size() == 38 && id.front() == '{' && id.back() == '}' &&
           SUCCEEDED(CLSIDFromString(std::wstring(id.begin(), id.end()).c_str(), &guid)) && guidText(guid) == id;
}

std::string addressText(const SOCKADDR* address) {
    if (!address)
        return {};
    const void* ip = nullptr;
    if (address->sa_family == AF_INET) {
        ip = &reinterpret_cast<const SOCKADDR_IN*>(address)->sin_addr;
    } else if (address->sa_family == AF_INET6) {
        const auto& v6 = reinterpret_cast<const SOCKADDR_IN6*>(address)->sin6_addr;
        if (IN6_IS_ADDR_V4MAPPED(&v6))
            ip = &v6.u.Byte[12];
    }
    char text[INET_ADDRSTRLEN]{};
    return ip && InetNtopA(AF_INET, const_cast<void*>(ip), text, sizeof(text)) ? text : "";
}

struct Winsock {
    WSADATA data{};
    bool ready = WSAStartup(MAKEWORD(2, 2), &data) == 0;
    ~Winsock() {
        if (ready)
            WSACleanup();
    }
};

bool socketSupport() {
    static Winsock winsock;
    return winsock.ready;
}

struct Wireless {
    HANDLE handle = nullptr;
    bool watching = false;
    std::mutex lock;
    struct Pause {
        unsigned long long generation = 0;
        std::set<std::string> resumed;
    };
    std::map<std::string, Pause> pauses;

    static void WINAPI notification(PWLAN_NOTIFICATION_DATA event, PVOID context) noexcept {
        if (!event || !event->pData || event->NotificationSource != WLAN_NOTIFICATION_SOURCE_ACM ||
            event->dwDataSize < sizeof(WLAN_CONNECTION_NOTIFICATION_DATA) ||
            (event->NotificationCode != wlan_notification_acm_disconnected &&
             event->NotificationCode != wlan_notification_acm_connection_complete))
            return;
        const auto& data = *static_cast<PWLAN_CONNECTION_NOTIFICATION_DATA>(event->pData);
        try {
            auto& self = *static_cast<Wireless*>(context);
            const auto id = guidText(event->InterfaceGuid);
            std::lock_guard guard(self.lock);
            if (event->NotificationCode == wlan_notification_acm_disconnected) {
                if (data.wlanReasonCode == WLAN_REASON_CODE_USER_CANCELLED) {
                    auto& pause = self.pauses[id];
                    ++pause.generation;
                    pause.resumed.clear();
                }
                return;
            }
            // A successful ACM event can arrive while the profile is inactive.
            // Never infer an SSID from a Windows profile name or a failed join.
            auto it = self.pauses.find(id);
            const auto& name = data.dot11Ssid;
            if (it != self.pauses.end() && data.wlanReasonCode == WLAN_REASON_CODE_SUCCESS && name.uSSIDLength &&
                name.uSSIDLength <= DOT11_SSID_MAX_LENGTH) {
                std::string ssid(reinterpret_cast<const char*>(name.ucSSID), name.uSSIDLength);
                if (ssid.find('\0') == std::string::npos &&
                    MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, ssid.data(), int(ssid.size()), nullptr, 0))
                    it->second.resumed.insert(std::move(ssid));
            }
        } catch (...) { /* No exceptions may escape into wlanapi. */
        }
    }

    Wireless() {
#ifndef QUOTA_TEST_NO_WLAN
        DWORD version = 0;
        if (WlanOpenHandle(2, nullptr, &version, &handle) != ERROR_SUCCESS) {
            handle = nullptr;
            return;
        }
        // ACM reports user disconnects without requesting location-sensitive MSM notifications.
        DWORD sources = WLAN_NOTIFICATION_SOURCE_ACM;
        watching =
            WlanRegisterNotification(handle, sources, TRUE, notification, this, nullptr, nullptr) == ERROR_SUCCESS;
#endif
    }
    ~Wireless() {
        if (handle)
            WlanCloseHandle(handle, nullptr);
    }
};

Wireless& wireless() {
    static Wireless state;
    return state;
}

struct FreeWireless {
    void operator()(void* p) const { WlanFreeMemory(p); }
};
template <class T> using WlanPtr = std::unique_ptr<T, FreeWireless>;

template <class T> WlanPtr<T> queryWifi(const GUID& id, WLAN_INTF_OPCODE code) {
    DWORD size = 0;
    void* data = nullptr;
    auto client = wireless().handle;
    if (!client || WlanQueryInterface(client, &id, code, nullptr, &size, &data, nullptr) != ERROR_SUCCESS)
        return {};
    WlanPtr<T> result(static_cast<T*>(data));
    if (size < sizeof(T))
        return {};
    return result;
}

// Query the WLAN details of this adapter, including local-only networks.
// ProfileName and NLM display names may be aliases, and the Internet profile
// can belong to a completely different interface.
std::vector<std::wstring> currentSsids(const GUID& id) {
#ifdef QUOTA_TEST_NO_WLAN
    if (testSsids)
        return testSsids(guidText(id));
#endif
    using namespace winrt::Windows::Networking::Connectivity;
    HRESULT hr = RoInitialize(RO_INIT_MULTITHREADED);
    if (hr == RPC_E_CHANGED_MODE)
        hr = RoInitialize(RO_INIT_SINGLETHREADED); // wx GUI thread
    if (FAILED(hr))
        return {};
    struct Apartment {
        ~Apartment() { RoUninitialize(); }
    } apartment;
    std::vector<std::wstring> names;
    try {
        for (const auto& profile : NetworkInformation::GetConnectionProfiles()) {
            if (!profile.IsWlanConnectionProfile())
                continue;
            const auto adapter = profile.NetworkAdapter();
            if (!adapter || adapter.NetworkAdapterId() != winrt::guid{id} ||
                profile.GetNetworkConnectivityLevel() == NetworkConnectivityLevel::None)
                continue;
            const auto details = profile.WlanConnectionProfileDetails();
            if (!details)
                return {};
            const auto ssid = details.GetConnectedSsid();
            names.emplace_back(ssid.c_str(), ssid.size());
        }
    } catch (const winrt::hresult_error&) {
        return {};
    }
    return names;
}

std::string connectedSsid(const GUID& id) {
    const auto names = currentSsids(id);
    if (names.size() != 1 || names.front().empty() || names.front().size() > DOT11_SSID_MAX_LENGTH ||
        names.front().find(L'\0') != std::wstring::npos)
        return {};
    // Compare UTF-8 bytes exactly as in saved profiles. Reject invalid UTF-16,
    // embedded NULs and names that cannot be represented by a 32-byte SSID.
    const auto& name = names.front();
    char bytes[DOT11_SSID_MAX_LENGTH];
    int size = WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, name.data(), int(name.size()), bytes,
                                   sizeof(bytes), nullptr, nullptr);
    return std::string(bytes, size);
}

// A Wi-Fi miniport may expose several logical interfaces, even with the
// HardwareInterface bit set. Use the primary instance ID of each present NIC.
std::set<std::string> physicalAdapterIds() {
    std::set<std::string> ids;
    auto devices = SetupDiGetClassDevsW(&GUID_DEVCLASS_NET, nullptr, nullptr, DIGCF_PRESENT);
    if (devices == INVALID_HANDLE_VALUE)
        return ids;
    struct ListGuard {
        HDEVINFO list;
        ~ListGuard() { SetupDiDestroyDeviceInfoList(list); }
    } guard{devices};

    SP_DEVINFO_DATA device{};
    device.cbSize = sizeof(device);
    for (DWORD i = 0; SetupDiEnumDeviceInfo(devices, i, &device); ++i) {
        HKEY key = SetupDiOpenDevRegKey(devices, &device, DICS_FLAG_GLOBAL, 0, DIREG_DRV, KEY_QUERY_VALUE);
        if (key == INVALID_HANDLE_VALUE)
            continue;
        DWORD flags = 0, bytes = sizeof(flags);
        wchar_t instance[40]{};
        bool physical = RegGetValueW(key, nullptr, L"Characteristics", RRF_RT_REG_DWORD, nullptr, &flags,
                                     &bytes) == ERROR_SUCCESS &&
                        physicalDriver(flags);
        bytes = sizeof(instance);
        bool hasId = physical && RegGetValueW(key, nullptr, L"NetCfgInstanceId", RRF_RT_REG_SZ, nullptr, instance,
                                              &bytes) == ERROR_SUCCESS;
        RegCloseKey(key);
        GUID guid{};
        if (hasId && SUCCEEDED(CLSIDFromString(instance, &guid)))
            ids.insert(guidText(guid));
    }
    return ids;
}

} // namespace

bool physicalDriver(unsigned flags) {
    return (flags & NCF_PHYSICAL) && !(flags & (NCF_VIRTUAL | NCF_SOFTWARE_ENUMERATED | NCF_HIDDEN));
}

// Only filter the chooser. Do not change Windows routes or override a saved binding.
bool hiddenAdapter(unsigned type, const std::string& name, const std::string& description) {
    if (type == IF_TYPE_SOFTWARE_LOOPBACK || type == IF_TYPE_TUNNEL || type == IF_TYPE_PPP)
        return true;
    auto text = name + " " + description;
    for (char& c : text)
        if (c >= 'A' && c <= 'Z')
            c = char(c - 'A' + 'a');
    for (const auto marker :
         {"vmware", "vmnet", "vpn", "wiresock", "wireguard", "wintun", "tap-windows", "tap-win32", "tailscale",
          "zerotier", "anyconnect", "globalprotect", "forticlient", "cisco secure client", "cloudflare warp"})
        if (text.find(marker) != std::string::npos)
            return true;
    return false;
}

namespace {

struct MacInterface {
    NET_LUID luid;
    ULONG address, mask;
    std::string mac;
};

std::string macText(const BYTE* bytes, ULONG length) {
    if (length != 6 || (bytes[0] & 1) || std::all_of(bytes, bytes + 6, [](BYTE b) { return b == 0; }))
        return {};
    constexpr char hex[] = "0123456789ABCDEF";
    std::string text;
    for (unsigned i = 0; i < 6; ++i) {
        if (i)
            text += ':';
        text += hex[bytes[i] >> 4];
        text += hex[bytes[i] & 15];
    }
    return text;
}

std::vector<Adapter> enumerateAdapters(AdapterQuery query, std::vector<MacInterface>* interfaces) {
    if (!socketSupport())
        return {};
    ULONG size = 16384;
    std::vector<BYTE> buffer;
    PIP_ADAPTER_ADDRESSES first = nullptr;
    ULONG status = ERROR_BUFFER_OVERFLOW;
    for (int i = 0; i < 3 && status == ERROR_BUFFER_OVERFLOW; ++i) {
        buffer.resize(size);
        first = reinterpret_cast<PIP_ADAPTER_ADDRESSES>(buffer.data());
        status = GetAdaptersAddresses(AF_INET,
                                      GAA_FLAG_SKIP_ANYCAST | GAA_FLAG_SKIP_MULTICAST | GAA_FLAG_SKIP_DNS_SERVER,
                                      nullptr, first, &size);
    }
    if (status != NO_ERROR)
        return {};
    const auto physical = physicalAdapterIds();
    std::vector<Adapter> items;
    for (auto* addr = first; addr; addr = addr->Next) {
        if (!addr->IfIndex || hiddenAdapter(addr->IfType, utf8(addr->FriendlyName), utf8(addr->Description)))
            continue;
        GUID guid{};
        if (ConvertInterfaceLuidToGuid(&addr->Luid, &guid) != NO_ERROR)
            continue;
        Adapter item;
        item.id = guidText(guid);
        if (!physical.contains(item.id))
            continue;
        item.name = utf8(addr->FriendlyName);
        item.wifi = addr->IfType == IF_TYPE_IEEE80211;
        item.ethernet = addr->IfType == IF_TYPE_ETHERNET_CSMACD;
        if (query == AdapterQuery::PhysicalWithSsid && item.wifi && addr->OperStatus == IfOperStatusUp)
            item.ssid = connectedSsid(guid);
        if (addr->OperStatus == IfOperStatusUp) {
            for (auto* u = addr->FirstUnicastAddress; u; u = u->Next) {
                if (u->DadState != IpDadStatePreferred)
                    continue;
                if (item.ip.empty())
                    item.ip = addressText(u->Address.lpSockaddr);
                if (!interfaces && !item.ip.empty())
                    break;
                if (interfaces && (item.ethernet || item.wifi) && u->Address.lpSockaddr &&
                    u->Address.lpSockaddr->sa_family == AF_INET && u->OnLinkPrefixLength <= 32) {
                    const auto* ip = reinterpret_cast<const sockaddr_in*>(u->Address.lpSockaddr);
                    const auto mask = u->OnLinkPrefixLength ? 0xffffffffu << (32 - u->OnLinkPrefixLength) : 0;
                    interfaces->push_back({addr->Luid, ntohl(ip->sin_addr.s_addr), mask,
                                           macText(addr->PhysicalAddress, addr->PhysicalAddressLength)});
                }
            }
        }
        items.push_back(std::move(item));
    }
    return items;
}

} // namespace

std::vector<Adapter> adapters(AdapterQuery query) {
    return enumerateAdapters(query, nullptr);
}

std::string reachableMac(const MIB_IPNET_ROW2& row, const MIB_IPFORWARD_ROW2& route) {
    if (row.State != NlnsReachable || row.IsUnreachable || row.InterfaceLuid.Value != route.InterfaceLuid.Value ||
        route.NextHop.si_family != AF_INET || route.NextHop.Ipv4.sin_addr.s_addr != INADDR_ANY)
        return {};
    return macText(row.PhysicalAddress, row.PhysicalAddressLength);
}

std::map<std::string, std::string> deviceMacs(const std::string& localIp, const std::vector<Device>& devices) {
    std::map<std::string, std::string> result;
    if (devices.empty())
        return result;
    std::vector<MacInterface> interfaces;
    enumerateAdapters(AdapterQuery::Physical, &interfaces);
    MIB_IPNET_TABLE2* table = nullptr;
    if (GetIpNetTable2(AF_INET, &table) != NO_ERROR)
        table = nullptr;
    std::unique_ptr<MIB_IPNET_TABLE2, decltype(&FreeMibTable)> guard(table, FreeMibTable);
    for (const auto& device : devices) {
        SOCKADDR_INET target{};
        target.si_family = AF_INET;
        if (InetPtonA(AF_INET, device.ip.c_str(), &target.Ipv4.sin_addr) != 1 ||
            addressText(reinterpret_cast<const SOCKADDR*>(&target)) != device.ip)
            continue;
        const auto ip = ntohl(target.Ipv4.sin_addr.s_addr);
        const MacInterface* selected = nullptr;
        for (const auto& iface : interfaces) {
            if (device.ip == localIp) {
                if (ip != iface.address)
                    continue;
            } else {
                if (ip == iface.address) {
                    selected = nullptr;
                    break;
                }
                if (!iface.mask || (ip & iface.mask) != (iface.address & iface.mask) ||
                    !(ip & ~iface.mask) || (ip | iface.mask) == 0xffffffffu || ip >= 0xe0000000u)
                    continue;
            }
            if (selected && selected->luid.Value != iface.luid.Value) {
                selected = nullptr;
                break;
            }
            selected = &iface;
        }
        if (!selected || selected->mac.empty())
            continue;
        if (device.ip == localIp) {
            result.emplace(device.ip, selected->mac);
            continue;
        }
        if (!table)
            continue;
        MIB_IPFORWARD_ROW2 route{};
        SOCKADDR_INET source{};
        if (GetBestRoute2(nullptr, 0, nullptr, &target, 0, &route, &source) != NO_ERROR ||
            route.InterfaceLuid.Value != selected->luid.Value)
            continue;
        for (ULONG i = 0; i < table->NumEntries; ++i) {
            const auto& row = table->Table[i];
            if (row.Address.Ipv4.sin_addr.s_addr != target.Ipv4.sin_addr.s_addr)
                continue;
            auto mac = reachableMac(row, route);
            if (!mac.empty() && mac != selected->mac)
                result.emplace(device.ip, std::move(mac));
        }
    }
    return result;
}

#ifdef QUOTA_TEST_NO_WLAN
void testWifiEvent(WLAN_NOTIFICATION_DATA& event) {
    Wireless::notification(&event, &wireless());
}
#endif

void resumeWifi(const std::string& adapterId, const std::string& ssid) {
    auto& state = wireless();
    std::lock_guard guard(state.lock);
    if (auto it = state.pauses.find(adapterId); it != state.pauses.end() && !ssid.empty())
        it->second.resumed.insert(ssid);
}

bool wifiPaused(const std::string& adapterId, const std::string& ssid) {
    auto& state = wireless();
    std::lock_guard guard(state.lock);
    auto it = state.pauses.find(adapterId);
    return it != state.pauses.end() && !it->second.resumed.contains(ssid);
}

bool resumeConnectedWifi(const std::string& adapterId, const std::string& ssid,
                         const std::atomic_bool& cancelled) {
    if (cancelled || ssid.empty() || adapterId.empty())
        return false;
    auto& state = wireless();
    unsigned long long generation;
    {
        std::lock_guard guard(state.lock);
        auto it = state.pauses.find(adapterId);
        if (it == state.pauses.end() || it->second.resumed.contains(ssid))
            return false;
        generation = it->second.generation;
    }

    // ACM can omit SSID data. Verify the current connection without a scan,
    // and never clear a newer manual disconnect that arrived during the read.
    GUID id{};
    if (!adapterGuid(adapterId, id) || connectedSsid(id) != ssid)
        return false;
#ifndef QUOTA_TEST_NO_WLAN
    // The connectivity profile may lag behind a just-received disconnect.
    auto link = queryWifi<WLAN_INTERFACE_STATE>(id, wlan_intf_opcode_interface_state);
    if (!link || *link != wlan_interface_state_connected)
        return false;
#endif
    std::lock_guard guard(state.lock);
    auto it = state.pauses.find(adapterId);
    return !cancelled && it != state.pauses.end() && it->second.generation == generation &&
           it->second.resumed.insert(ssid).second;
}

bool reconnectWifi(const std::string& adapterId, const std::string& ssid, const std::atomic_bool& cancelled) {
    GUID id{};
    if (ssid.empty() || !adapterGuid(adapterId, id) || !wireless().watching)
        return false;
    auto disconnected = [&] {
        auto state = queryWifi<WLAN_INTERFACE_STATE>(id, wlan_intf_opcode_interface_state);
        return state && *state == wlan_interface_state_disconnected && !wifiPaused(adapterId, ssid);
    };
    if (!disconnected())
        return false;

    // Ask Windows to use one unambiguous saved profile. Looking for nearby
    // networks requires location access and doesn't guarantee availability.
    const auto profile = wifiReconnectProfile(adapterId, ssid);
    if (profile.empty())
        return false;
    auto autoconfig = queryWifi<BOOL>(id, wlan_intf_opcode_autoconf_enabled);
    auto radio = queryWifi<WLAN_RADIO_STATE>(id, wlan_intf_opcode_radio_state);
    if (!autoconfig || !*autoconfig || !radio || radio->dwNumberOfPhys > WLAN_MAX_PHY_INDEX)
        return false;
    const auto* phys = radio->PhyRadioState;
    if (std::none_of(phys, phys + radio->dwNumberOfPhys, [](const auto& phy) {
            return phy.dot11SoftwareRadioState == dot11_radio_state_on &&
                   phy.dot11HardwareRadioState == dot11_radio_state_on;
        }))
        return false;

    WLAN_CONNECTION_PARAMETERS params{};
    params.wlanConnectionMode = wlan_connection_mode_profile;
    params.strProfile = profile.c_str();
    params.dot11BssType = dot11_BSS_type_infrastructure;
    // Profile reads can take time. Never replace an active or pending connection.
    return disconnected() && !cancelled.load() &&
           WlanConnect(wireless().handle, &id, &params, nullptr) == ERROR_SUCCESS;
}

namespace {

struct DpapiOutput {
    DATA_BLOB blob{};
    ~DpapiOutput() {
        if (blob.pbData) {
            SecureZeroMemory(blob.pbData, blob.cbData);
            LocalFree(blob.pbData);
        }
    }
};

} // namespace

std::string protect(const std::string& plain) {
    if (plain.empty())
        return {};
    if (plain.size() > 65536)
        throw std::runtime_error("Password too long");
    DATA_BLOB input{DWORD(plain.size()), reinterpret_cast<BYTE*>(const_cast<char*>(plain.data()))};
    DpapiOutput output;
    if (!CryptProtectData(&input, L"Quota Desktop", nullptr, nullptr, nullptr, CRYPTPROTECT_UI_FORBIDDEN,
                          &output.blob))
        throw std::runtime_error("DPAPI encryption failed");
    constexpr DWORD flags = CRYPT_STRING_BASE64 | CRYPT_STRING_NOCRLF;
    DWORD length = 0;
    if (!CryptBinaryToStringA(output.blob.pbData, output.blob.cbData, flags, nullptr, &length))
        throw std::runtime_error("Password encoding failed");
    std::string result(length, '\0');
    if (!CryptBinaryToStringA(output.blob.pbData, output.blob.cbData, flags, result.data(), &length))
        throw std::runtime_error("Password encoding failed");
    result.resize(length);
    return result;
}

std::string unprotect(const std::string& encoded) {
    if (encoded.empty())
        return {};
    if (encoded.size() > 131072)
        throw std::runtime_error("Invalid password data");
    std::vector<BYTE> bytes(encoded.size());
    DWORD count = DWORD(bytes.size());
    if (!CryptStringToBinaryA(encoded.data(), DWORD(encoded.size()), CRYPT_STRING_BASE64, bytes.data(), &count,
                              nullptr, nullptr))
        throw std::runtime_error("Invalid password data");
    DATA_BLOB input{count, bytes.data()};
    DpapiOutput output;
    if (!CryptUnprotectData(&input, nullptr, nullptr, nullptr, nullptr, CRYPTPROTECT_UI_FORBIDDEN, &output.blob))
        throw std::runtime_error("DPAPI decryption failed");
    return {reinterpret_cast<const char*>(output.blob.pbData), output.blob.cbData};
}

bool setStartup(bool enabled) {
    constexpr wchar_t path[] = L"Software\\Microsoft\\Windows\\CurrentVersion\\Run";
    constexpr wchar_t name[] = L"QuotaDesktop";
    if (!enabled) {
        auto result = RegDeleteKeyValueW(HKEY_CURRENT_USER, path, name);
        return result == ERROR_SUCCESS || result == ERROR_FILE_NOT_FOUND || result == ERROR_PATH_NOT_FOUND;
    }
    std::wstring file(32768, L'\0');
    DWORD n = GetModuleFileNameW(nullptr, file.data(), DWORD(file.size()));
    if (n == 0 || n >= file.size())
        return false;
    file.resize(n);
    std::wstring command = L"\"" + file + L"\"";
    if (command.size() > 260)
        return false;
    return RegSetKeyValueW(HKEY_CURRENT_USER, path, name, REG_SZ, command.c_str(),
                           DWORD((command.size() + 1) * sizeof(wchar_t))) == ERROR_SUCCESS;
}

namespace {

struct Origin {
    std::wstring host;
    INTERNET_PORT port = 80;
    bool tls = false;

    // Parse exactly a server origin. Never accept userinfo, paths, query strings
    // or URL escapes in profile settings.
    bool parse(std::string value) {
        if (value.starts_with("https://")) {
            tls = true;
            port = 443;
            value.erase(0, 8);
        } else if (value.starts_with("http://"))
            value.erase(0, 7);
        if (value.ends_with('/'))
            value.pop_back();
        if (auto colon = value.find(':'); colon != std::string::npos) {
            unsigned int number = 0;
            auto* end = value.data() + value.size();
            auto result = std::from_chars(value.data() + colon + 1, end, number);
            if (result.ec != std::errc{} || result.ptr != end || !number || number > 65535)
                return false;
            port = INTERNET_PORT(number);
            value.erase(colon);
        }
        if (value.empty() || value.size() > 253 || value.starts_with('.') || value.ends_with('.') ||
            value.find("..") != std::string::npos ||
            value.find_first_not_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789.-") !=
                std::string::npos)
            return false;
        host.assign(value.begin(), value.end());
        return true;
    }
};

struct Interface {
    NET_IFINDEX index = 0;
    std::string adapter, ssid, network;
    bool wifi = false;

    bool identify(const NET_LUID& luid, const std::string& wantedAdapter, const std::string& wantedSsid) {
        MIB_IF_ROW2 iface{};
        iface.InterfaceLuid = luid;
        if (GetIfEntry2(&iface) != NO_ERROR || !iface.InterfaceIndex || iface.OperStatus != IfOperStatusUp)
            return false;
        index = iface.InterfaceIndex;
        adapter = guidText(iface.InterfaceGuid);
        if (adapter.empty() || (!wantedAdapter.empty() && adapter != wantedAdapter))
            return false;
#ifdef QUOTA_TEST_NO_WLAN
        // Exercise the wireless path using only the test server on 127.0.0.1.
        wifi = true;
#else
        wifi = luid.Info.IfType == IF_TYPE_IEEE80211;
#endif
        if (wifi && !wantedSsid.empty())
            ssid = connectedSsid(iface.InterfaceGuid);
        // IP Helper provides a network identifier without a Wi-Fi scan.
        // A missing identifier on unbound Wi-Fi forbids unattended login.
        if (!IsEqualGUID(iface.NetworkGuid, GUID_NULL))
            network = guidText(iface.NetworkGuid);
        return ssid == wantedSsid;
    }

    bool select(const std::string& id, const std::string& wantedSsid) {
        GUID guid{};
        NET_LUID luid{};
        return adapterGuid(id, guid) && ConvertInterfaceGuidToLuid(&guid, &luid) == NO_ERROR &&
               identify(luid, id, wantedSsid);
    }

    bool operator==(const Interface&) const = default;
};

struct Route : Interface {
    SOCKADDR_INET target{};
    std::string local, remote;

    bool lookup(const std::string& wantedAdapter, const std::string& wantedSsid, NET_IFINDEX selected) {
        MIB_IPFORWARD_ROW2 row{};
        SOCKADDR_INET source{};
        // Only automatic mode asks Windows for its preferred interface.
        if (wantedAdapter.empty() &&
            GetBestInterfaceEx(reinterpret_cast<SOCKADDR*>(&target), &selected) != NO_ERROR)
            return false;
        if (!selected || GetBestRoute2(nullptr, selected, nullptr, &target, 0, &row, &source) != NO_ERROR ||
            row.InterfaceIndex != selected || !identify(row.InterfaceLuid, wantedAdapter, wantedSsid) ||
            index != selected)
            return false;
        local = addressText(reinterpret_cast<const SOCKADDR*>(&source));
        remote = addressText(reinterpret_cast<const SOCKADDR*>(&target));
        return !local.empty() && local != "0.0.0.0" && !remote.empty() && remote != "0.0.0.0";
    }

    bool matches(const Route& other) const {
        return Interface::operator==(other) && local == other.local && remote == other.remote;
    }
};

// A cancelled DNS request may still complete after the client is destroyed.
// The completion callback owns a reference to all the data Windows may access.
struct DnsLookup {
    std::wstring host;
    DNS_QUERY_REQUEST request{};
    DNS_QUERY_RESULT result{};
    DNS_QUERY_CANCEL cancel{};
    HANDLE done = CreateEventW(nullptr, TRUE, FALSE, nullptr);

    ~DnsLookup() {
        if (result.pQueryRecords)
            DnsRecordListFree(result.pQueryRecords, DnsFreeRecordList);
        if (done)
            CloseHandle(done);
    }

    static void WINAPI complete(void* context, DNS_QUERY_RESULT*) noexcept {
        std::unique_ptr<std::shared_ptr<DnsLookup>> owner(static_cast<std::shared_ptr<DnsLookup>*>(context));
        SetEvent((*owner)->done);
    }
};

std::shared_ptr<DnsLookup> beginDns(const std::wstring& host, NET_IFINDEX selected, WORD type) {
    auto lookup = std::make_shared<DnsLookup>();
    if (!lookup->done)
        return {};
    lookup->host = host;
    auto& query = lookup->request;
    query.Version = DNS_QUERY_REQUEST_VERSION1;
    query.QueryName = lookup->host.c_str();
    query.QueryType = type;
    // The interface selects the DNS servers, including IPv6-only servers.
    // The requested record family is independent of the DNS transport.
    query.InterfaceIndex = selected;
    // Avoid another network's cached answer, suffixes and NetBIOS/LLMNR fallback.
    query.QueryOptions =
        DNS_QUERY_BYPASS_CACHE | DNS_QUERY_TREAT_AS_FQDN | DNS_QUERY_NO_NETBT | DNS_QUERY_NO_MULTICAST;
    query.pQueryCompletionCallback = DnsLookup::complete;
    lookup->result.Version = DNS_QUERY_RESULTS_VERSION1;
    auto* owner = new std::shared_ptr<DnsLookup>(lookup);
    query.pQueryContext = owner;
    auto submit = &DnsQueryEx;
#ifdef QUOTA_TEST_NO_WLAN
    if (testDnsQuery)
        submit = testDnsQuery;
#endif
    auto status = submit(&query, &lookup->result, &lookup->cancel);
    if (status != DNS_REQUEST_PENDING) {
        delete owner; // Synchronous completion has no callback.
        if (status != ERROR_SUCCESS)
            return {};
        SetEvent(lookup->done);
    }
    return lookup;
}

std::vector<IN_ADDR> resolve(const std::wstring& host, NET_IFINDEX selected) {
    std::vector<IN_ADDR> ips;
    if (!selected) {
        ADDRINFOW hints{};
        hints.ai_family = AF_INET;
        hints.ai_socktype = SOCK_STREAM;
        hints.ai_protocol = IPPROTO_TCP;
        PADDRINFOW raw = nullptr;
        if (GetAddrInfoW(host.c_str(), nullptr, &hints, &raw) != 0)
            return {};
        std::unique_ptr<ADDRINFOW, decltype(&FreeAddrInfoW)> addresses(raw, &FreeAddrInfoW);
        for (auto* addr = addresses.get(); addr; addr = addr->ai_next)
            if (addr->ai_family == AF_INET && addr->ai_addrlen >= sizeof(SOCKADDR_IN))
                ips.push_back(reinterpret_cast<const SOCKADDR_IN*>(addr->ai_addr)->sin_addr);
        return ips;
    }

    IN_ADDR ip{};
    if (InetPtonW(AF_INET, host.c_str(), &ip) == 1)
        return {ip};
    if (_wcsicmp(host.c_str(), L"localhost") == 0) {
        ip.s_addr = htonl(INADDR_LOOPBACK);
        return {ip};
    }

    auto lookup = beginDns(host, selected, DNS_TYPE_A);
    if (!lookup)
        return {};
    if (WaitForSingleObject(lookup->done, 4000) != WAIT_OBJECT_0) {
        DnsCancelQuery(&lookup->cancel);
        return {};
    }
    if (lookup->result.QueryStatus != ERROR_SUCCESS)
        return {};
    for (auto* record = lookup->result.pQueryRecords; record; record = record->pNext) {
        if (record->wType == DNS_TYPE_A && record->Flags.S.Section == DnsSectionAnswer) {
            ip.s_addr = record->Data.A.IpAddress;
            ips.push_back(ip);
        }
    }
    return ips;
}

struct CloseHttp {
    void operator()(HINTERNET h) const { WinHttpCloseHandle(h); }
};
using HttpHandle = std::unique_ptr<void, CloseHttp>;

bool checkEndpoint(HINTERNET request, const Route& route) {
    WINHTTP_CONNECTION_INFO info{};
    DWORD size = sizeof(info);
    info.cbSize = size;
    return WinHttpQueryOption(request, WINHTTP_OPTION_CONNECTION_INFO, &info, &size) &&
           route.local == addressText(reinterpret_cast<SOCKADDR*>(&info.LocalAddress)) &&
           route.remote == addressText(reinterpret_cast<SOCKADDR*>(&info.RemoteAddress));
}

} // namespace

// No waiting on the UI thread. A and AAAA expire independently, and each name is
// queried only once per family even if several applications share the rule.
struct DestinationDns::State {
    Interface binding;
    struct Entry {
        std::shared_ptr<DnsLookup> query;
        ULONGLONG due = 0, expires = 0, started = 0;
        std::vector<std::string> addresses;

        ~Entry() { cancel(); }
        void cancel() {
            if (query && WaitForSingleObject(query->done, 0) != WAIT_OBJECT_0)
                DnsCancelQuery(&query->cancel);
            query.reset();
        }
        void poll(ULONGLONG now, WORD type) {
            if (now >= expires)
                addresses.clear();
            if (!query)
                return;
            // A completed query may have sat in the UI queue through sleep or a long modal prompt.
            // A late poll must not give an old IP a fresh lifetime.
            if (now - started >= 4000) {
                cancel();
                return;
            }
            if (WaitForSingleObject(query->done, 0) != WAIT_OBJECT_0)
                return;
            auto answer = std::move(query);
            if (answer->result.QueryStatus != ERROR_SUCCESS)
                return;
            addresses.clear();
            DWORD ttl = 300;
            for (auto* r = answer->result.pQueryRecords; r; r = r->pNext) {
                if (r->Flags.S.Section != DnsSectionAnswer)
                    continue;
                if (r->wType == DNS_TYPE_CNAME)
                    ttl = std::min(ttl, r->dwTtl);
                if (r->wType != type || addresses.size() >= 64)
                    continue;
                char ip[INET6_ADDRSTRLEN]{};
                const bool v4 = type == DNS_TYPE_A;
                const auto* bytes = v4 ? reinterpret_cast<const BYTE*>(&r->Data.A.IpAddress)
                                       : reinterpret_cast<const BYTE*>(&r->Data.AAAA.Ip6Address);
                // ETW exposes IPv4-mapped addresses as dotted IPv4 text (see ipText).
                static constexpr BYTE mapped[] = {0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0xff, 0xff};
                const bool mappedV4 = !v4 && std::equal(std::begin(mapped), std::end(mapped), bytes);
                if (!InetNtopA(v4 || mappedV4 ? AF_INET : AF_INET6, bytes + (mappedV4 ? 12 : 0), ip, sizeof(ip)))
                    continue;
                ttl = std::min(ttl, r->dwTtl);
                if (std::find(addresses.begin(), addresses.end(), ip) == addresses.end())
                    addresses.emplace_back(ip);
            }
            if (!addresses.empty()) {
                expires = started + std::max<DWORD>(5, ttl) * 1000;
                due = expires - 2000;
            }
        }
    };
    std::map<std::pair<std::string, WORD>, Entry> entries;
};

size_t DestinationDns::poll(std::vector<Exclusion>& rules, const std::string& adapter, const std::string& account) {
    Interface current;
    const bool available = std::any_of(rules.begin(), rules.end(), [](const auto& rule) {
        return !rule.host.empty();
    }) && current.select(adapter, {});
    std::set<std::string> names;
    for (auto& rule : rules) {
        rule.resolved.clear();
        rule.resolvedNetwork.clear();
        if (!rule.host.empty() && rule.applies(account, current.network))
            names.insert(rule.host);
    }
    if (names.empty() || !available) {
        reset();
        return names.size();
    }
    constexpr WORD types[] = {DNS_TYPE_A, DNS_TYPE_AAAA};
    if (!state || state->binding != current || state->entries.size() != names.size() * 2 ||
        !std::all_of(names.begin(), names.end(), [&](const auto& name) {
            return state->entries.contains({name, types[0]});
        })) {
        state = std::make_shared<State>();
        state->binding = current;
        for (auto& name : names)
            for (auto type : types)
                state->entries.try_emplace({name, type});
    }
    const auto now = GetTickCount64();
    size_t active = 0;
    std::vector<decltype(state->entries)::iterator> ready;
    for (auto it = state->entries.begin(); it != state->entries.end(); ++it) {
        auto& entry = it->second;
        entry.poll(now, it->first.second);
        if (entry.query)
            ++active;
        else if (now >= entry.due)
            ready.push_back(it);
    }
    std::stable_sort(ready.begin(), ready.end(), [](auto a, auto b) { return a->second.due < b->second.due; });
    for (auto it : ready) {
        if (active++ >= 8)
            break;
        auto& [key, entry] = *it;
        entry.due = now + 30000; // retry on error
        entry.started = now;
        entry.query = beginDns(std::wstring(key.first.begin(), key.first.end()), current.index, key.second);
        entry.poll(now, key.second);
    }
    for (auto& rule : rules) {
        if (rule.host.empty() || !rule.applies(account, current.network))
            continue;
        rule.resolvedNetwork = current.network;
        for (auto type : types) {
            const auto& ips = state->entries.at({rule.host, type}).addresses;
            rule.resolved.insert(rule.resolved.end(), ips.begin(), ips.end());
        }
        if (!rule.resolved.empty())
            names.erase(rule.host);
    }
    return names.size();
}

std::string localComputerName() {
    wchar_t name[MAX_COMPUTERNAME_LENGTH + 1]{};
    DWORD size = DWORD(std::size(name));
    return GetComputerNameW(name, &size) ? utf8(name) : std::string{};
}

// RFC 1002 §4.2.18. Only an active, unique workstation (<00>) names a PC.
// Never present a group/domain name, MAC address or service as its identity.
std::string workstationName(std::string_view packet, unsigned transaction) {
    const auto byte = [&](size_t i) { return static_cast<unsigned char>(packet[i]); };
    const auto word = [&](size_t i) { return unsigned(byte(i) * 256 + byte(i + 1)); };
    if (packet.size() < 13 || word(0) != transaction || (word(2) & 0xfa0f) != 0x8000 || word(4) != 0 ||
        word(6) != 1)
        return {};
    size_t pos = 12;
    while (pos < packet.size() && byte(pos)) {
        auto length = byte(pos++);
        if (length > 63 || length > packet.size() - pos)
            return {};
        pos += length;
    }
    if (packet.size() - pos < 12 || word(pos + 1) != 0x21 || word(pos + 3) != 1)
        return {};
    const size_t size = word(pos + 9);
    pos += 11;
    const size_t count = byte(pos++);
    if (size > packet.size() - pos + 1 || size < 1 + 18 * count)
        return {};
    for (size_t i = 0; i < count; ++i, pos += 18) {
        if (byte(pos + 15) != 0 || (word(pos + 16) & 0x9c00) != 0x0400)
            continue;
        auto name = packet.substr(pos, 15);
        while (!name.empty() && name.back() == ' ')
            name.remove_suffix(1);
        if (name.empty() ||
            std::any_of(name.begin(), name.end(), [](unsigned char c) { return c < 32 || c == 127; }))
            continue;
        wchar_t decoded[16]{};
        if (MultiByteToWideChar(CP_OEMCP, 0, name.data(), int(name.size()), decoded, 15))
            return utf8(decoded);
    }
    return {};
}

std::string computerNameAt(const std::string& target, const std::string& local, const std::string& binding) {
    if (target == local || !socketSupport())
        return {};
    const auto adapter = binding.substr(0, binding.find('|'));
    const auto physical = adapters();
    if (std::none_of(physical.begin(), physical.end(), [&](const Adapter& a) { return a.id == adapter; }))
        return {};
    // Client::networkId = adapter|server IP|Windows network GUID|optional SSID.
    const auto network = binding.find('|', adapter.size() + 1);
    if (network == std::string::npos)
        return {};
    const auto ssid = binding.find('|', network + 1);
    Interface iface;
    if (ssid == std::string::npos || !iface.select(adapter, binding.substr(ssid + 1)) ||
        iface.network != binding.substr(network + 1, ssid - network - 1) ||
        (iface.wifi && iface.ssid.empty() && iface.network.empty()))
        return {};
    MIB_UNICASTIPADDRESS_ROW address{};
    address.InterfaceIndex = iface.index;
    address.Address.Ipv4.sin_family = AF_INET;
    sockaddr_in dest{};
    dest.sin_family = AF_INET;
    dest.sin_port = htons(137);
    if (InetPtonA(AF_INET, target.c_str(), &dest.sin_addr) != 1 ||
        InetPtonA(AF_INET, local.c_str(), &address.Address.Ipv4.sin_addr) != 1 ||
        GetUnicastIpAddressEntry(&address) != NO_ERROR || address.DadState != IpDadStatePreferred ||
        !address.OnLinkPrefixLength || address.OnLinkPrefixLength > 30)
        return {};
    const auto ip = ntohl(dest.sin_addr.s_addr);
    const auto mask = 0xffffffffu << (32 - address.OnLinkPrefixLength);
    if ((ip & mask) != (ntohl(address.Address.Ipv4.sin_addr.s_addr) & mask) || !(ip & ~mask) ||
        (ip | mask) == 0xffffffffu || ip >= 0xe0000000u)
        return {};

    struct Socket {
        SOCKET fd = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
        ~Socket() {
            if (fd != INVALID_SOCKET)
                closesocket(fd);
        }
    } sock;
    const auto index = htonl(iface.index);
    DWORD timeout = 900;
    if (sock.fd == INVALID_SOCKET ||
        setsockopt(sock.fd, IPPROTO_IP, IP_UNICAST_IF, reinterpret_cast<const char*>(&index), sizeof(index)) ||
        setsockopt(sock.fd, SOL_SOCKET, SO_RCVTIMEO, reinterpret_cast<const char*>(&timeout), sizeof(timeout)) ||
        bind(sock.fd, reinterpret_cast<sockaddr*>(&address.Address.Ipv4), sizeof(sockaddr_in)) ||
        connect(sock.fd, reinterpret_cast<sockaddr*>(&dest), sizeof(dest)))
        return {};

    // One directed node status query for the listed device. No broadcasts or retries.
    GUID id{};
    if (FAILED(CoCreateGuid(&id)))
        return {};
    char request[50]{};
    request[0] = char(id.Data1 >> 8);
    request[1] = char(id.Data1);
    request[5] = 1;
    request[12] = 32;
    request[13] = 'C';
    request[14] = 'K';
    std::fill(request + 15, request + 45, 'A');
    request[47] = 0x21;
    request[49] = 1;
    if (send(sock.fd, request, sizeof(request), 0) != int(sizeof(request)))
        return {};
    char reply[4096];
    const auto n = recv(sock.fd, reply, sizeof(reply), 0);
    return n > 0 ? workstationName({reply, size_t(n)}, id.Data1 & 0xffff) : std::string{};
}

struct Client::Impl {
    Origin origin;
    std::string adapter, ssid, lastError;
    Route route;
    std::shared_ptr<void> session;
    HttpHandle connection;
    std::shared_ptr<int> generation;
    std::weak_ptr<int> parent;
    bool history = false;
    bool disableKeepAlive = false;

    struct RequestError {
        DWORD code = 0;
        const char* phase = nullptr;
        bool transfer = false;
    };
    Response requestOnce(const std::string& method, const std::string& path, const std::string& body,
                         const std::function<bool()>& cancelled, RequestError& error, bool quotaRetry);

    bool fail(std::string error) {
        lastError = std::move(error);
        route = {};
        generation.reset();
        connection.reset();
        session.reset();
        return false;
    }

    bool routeValid() const {
        Route current;
        current.target = route.target;
        return !route.local.empty() && current.lookup(adapter, ssid, route.index) && current.matches(route);
    }

    bool openSession() {
        if (session)
            return true;
        if (history)
            return false;
        session = HttpHandle(WinHttpOpen(L"Quota Desktop", WINHTTP_ACCESS_TYPE_NO_PROXY, nullptr, nullptr, 0));
        DWORD attempts = 1;
        if (!session || !WinHttpSetTimeouts(session.get(), 4000, 5000, 7000, 8000) ||
            !WinHttpSetOption(session.get(), WINHTTP_OPTION_CONNECT_RETRIES, &attempts, sizeof(attempts)))
            return fail("WinHTTP initialization failed");
        // WinHTTP takes a host-order interface index on a fresh session. Set
        // it before creating any connection, including for HTTPS and retries.
        if (!adapter.empty() &&
            (!route.index || !WinHttpSetOption(session.get(), WINHTTP_OPTION_NETWORK_INTERFACE_AFFINITY,
                                               &route.index, sizeof(route.index))))
            return fail("Cannot bind WinHTTP to selected adapter");
        return true;
    }

    bool open() {
        if (connection)
            return true;
        if (!openSession())
            return false;
        connection.reset(WinHttpConnect(session.get(), origin.host.c_str(), origin.port, 0));
        return connection || fail("WinHTTP connection failed");
    }
};

Client::Client(std::string server, std::string adapterId, std::string ssid, bool disableKeepAlive)
    : impl(std::make_unique<Impl>()) {
    impl->origin.parse(std::move(server));
    impl->adapter = std::move(adapterId);
    impl->ssid = std::move(ssid);
    impl->disableKeepAlive = disableKeepAlive;
}
Client::~Client() = default;
Client::Client(Client&&) noexcept = default;
Client& Client::operator=(Client&&) noexcept = default;

std::string Client::localIp() const {
    return impl->route.local;
}
std::string Client::serverIp() const {
    return impl->route.remote;
}
bool Client::identified() const {
    return !impl->route.wifi || !impl->route.ssid.empty() || !impl->route.network.empty();
}
std::string Client::networkId() const {
    auto& r = impl->route;
    return r.adapter + "|" + r.remote + "|" + r.network + "|" + r.ssid;
}
std::string Client::error() const {
    return impl->lastError;
}
void Client::setDisableKeepAlive(bool disable) {
    impl->disableKeepAlive = disable;
}
std::unique_ptr<Client> Client::historyReader() {
    auto& s = *impl;
    if (!s.session || s.history || s.route.local.empty())
        return {};
    auto reader = std::make_unique<Client>("", s.adapter, s.ssid, s.disableKeepAlive);
    auto& copy = *reader->impl;
    copy.origin = s.origin;
    copy.route = s.route;
    copy.session = s.session;
    copy.history = true;
    if (!s.generation)
        s.generation = std::make_shared<int>();
    copy.parent = s.generation;
    return reader;
}
bool Client::historyValid() const {
    return impl->history && !impl->parent.expired();
}
void Client::clearCookies() {
    impl->generation.reset();
    impl->connection.reset();
    impl->session.reset();
}

ProbeResult probeServer(const std::string& server, const std::string& adapter, bool russian, bool disableKeepAlive,
                        const std::function<void(const std::string&)>& diagnostic) {
    Client http(server, adapter, {}, disableKeepAlive);
    ProbeResult out;
    if (!http.prepare()) {
        out.result.error = true;
        out.result.message = http.error();
        return out;
    }
    out.local = http.localIp();
    out.remote = http.serverIp();
    Request request;
    request.action = Action::Probe;
    request.russian = russian;
    out.result = Core().run(request, [&](const auto& method, const auto& path, const auto& body) {
        if (method != "GET" || path != "/api/v1/Ship" || !body.empty())
            return Response{};
        return http.request(method, path, {}, {}, diagnostic);
    });
    return out;
}

bool Client::prepare() {
    auto& s = *impl;
    if (s.history)
        return false;
    if (s.origin.host.empty())
        return s.fail("Invalid server address");
    if (!socketSupport())
        return s.fail("Windows network unavailable");
    Interface selected;
    if (!s.adapter.empty() && !selected.select(s.adapter, s.ssid)) {
        if (!selected.wifi || s.ssid.empty())
            return s.fail("Selected network adapter unavailable");
        return s.fail(selected.ssid.empty() ? "Cannot verify the current Wi-Fi SSID"
                                            : "Connected to a different Wi-Fi network");
    }
    auto addresses = resolve(s.origin.host, selected.index);
    if (addresses.empty())
        return s.fail("Cannot resolve server address");
    for (const auto& address : addresses) {
        Route fresh;
        fresh.target.Ipv4.sin_family = AF_INET;
        fresh.target.Ipv4.sin_addr = address;
        if (!fresh.lookup(s.adapter, s.ssid, selected.index) || (selected.index && !(selected == fresh)))
            continue;
        if (!fresh.matches(s.route))
            clearCookies();
        s.route = std::move(fresh);
        s.lastError.clear();
        return true;
    }
    return s.fail("No matching route to server on selected network");
}

Response Client::request(const std::string& method, const std::string& path, const std::string& body,
                         const std::function<bool()>& cancelled,
                         const std::function<void(const std::string&)>& diagnostic) {
    auto& s = *impl;
    if (s.route.local.empty())
        return {};
    if ((method != "GET" && method != "POST") || !path.starts_with("/api/v1/") ||
        path.find("..") != std::string::npos || path.find("//") != std::string::npos ||
        path.find_first_not_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789./?=&_-") !=
            std::string::npos ||
        path.size() > 4096 || body.size() > 1024 * 1024) {
        s.lastError = "Invalid API request";
        return {};
    }
    if (s.history && (!historyValid() || method != "GET" || !body.empty()))
        return {};
    if (method == "POST" && path == "/api/v1/Authentication/Login" && s.generation)
        clearCookies(); // Never share a new login with an earlier reader.
    const bool daily = method == "GET" && body.empty() && path == "/api/v1/Internet/Traffic/Me/DailyUsage";
    constexpr std::string_view usage = "/api/v1/Internet/Traffic/Me/Quota?methodId=";
    const bool quotaGet = method == "GET" && body.empty() && path.starts_with(usage) &&
                          path.size() > usage.size() && path.find_first_not_of("0123456789", usage.size()) == path.npos;
    const auto started = GetTickCount64();
    for (unsigned attempt = 0;; ++attempt) {
        Impl::RequestError error;
        auto result = s.requestOnce(method, path, body, cancelled, error, quotaGet && attempt);
        if (attempt && diagnostic)
            diagnostic("winhttp retry_result=" + std::to_string(result.status));
        if (!error.phase)
            return result;

        const bool transient = error.transfer &&
                               (error.code == ERROR_WINHTTP_CONNECTION_ERROR || error.code == ERROR_WINHTTP_TIMEOUT ||
                                error.code == ERROR_WINHTTP_CANNOT_CONNECT);
        const bool retain = transient && s.routeValid();
        // The session owns cookies and adapter affinity. Only retire the broken
        // connection while the pinned endpoint and the entire route still match.
        auto message = "WinHTTP error " + std::to_string(error.code);
        if (retain) {
            s.lastError = std::move(message);
            s.connection.reset();
        } else
            s.fail(std::move(message));

        const bool timeout = retain && error.code == ERROR_WINHTTP_TIMEOUT && !(cancelled && cancelled());
        // Share one retry with connection resets. Do not replay a slow quota
        // read after a long stall, or broaden the policy to other requests.
        const bool retry = retain && !attempt && method == "GET" && body.empty() &&
                           (error.code == ERROR_WINHTTP_CONNECTION_ERROR ||
                            (timeout && ((quotaGet && GetTickCount64() - started < 15000) ||
                                         (daily && GetTickCount64() - started < 45000)))) &&
                           !(cancelled && cancelled());
        if (diagnostic)
            diagnostic(std::string("winhttp phase=") + error.phase + " error=" + std::to_string(error.code) +
                       " retry=" + (retry ? "1" : "0") + " cookies=" + (retain ? "retained" : "cleared"));
        if (!retry)
            return {0, {}, timeout};
    }
}

Response Client::Impl::requestOnce(const std::string& method, const std::string& path, const std::string& body,
                                   const std::function<bool()>& cancelled, RequestError& error, bool quotaRetry) {
    if (!open())
        return {};
    const std::wstring resource(path.begin(), path.end());
    HttpHandle request(WinHttpOpenRequest(connection.get(), method == "GET" ? L"GET" : L"POST", resource.c_str(),
                                          nullptr, nullptr, nullptr, origin.tls ? WINHTTP_FLAG_SECURE : 0));
    auto failed = [&](std::string message) {
        request.reset();
        fail(std::move(message));
        return Response{};
    };
    auto httpError = [&](const char* phase, bool transfer = false) {
        error = {GetLastError(), phase, transfer};
        return Response{};
    };
    if (!request)
        return httpError("open");
    DWORD disable = WINHTTP_DISABLE_REDIRECTS | WINHTTP_DISABLE_AUTHENTICATION;
    if (disableKeepAlive || quotaRetry || history)
        disable |= WINHTTP_DISABLE_KEEP_ALIVE;
    const bool daily = method == "GET" && path == "/api/v1/Internet/Traffic/Me/DailyUsage";
    int receiveMs = daily ? 30000 : quotaRetry ? 3000 : 0;
#ifdef QUOTA_TEST_NO_WLAN
    if (testReceiveTimeoutMs)
        receiveMs = testReceiveTimeoutMs;
#endif
    if (receiveMs && !WinHttpSetTimeouts(request.get(), daily ? 4000 : 1000, daily ? 5000 : 1500,
                                          daily ? 7000 : 1500, receiveMs))
        return httpError("timeouts");
    if (!WinHttpSetOption(request.get(), WINHTTP_OPTION_DISABLE_FEATURE, &disable, sizeof(disable)))
        return httpError("configure");

    // Pin DNS resolution without changing the Host header, TLS SNI or certificate
    // checks. A fresh WinHTTP session also means a fresh, private cookie jar.
    std::wstring ip(route.remote.begin(), route.remote.end());
    if (ip != origin.host && !WinHttpSetOption(request.get(), WINHTTP_OPTION_RESOLUTION_HOSTNAME, ip.data(),
                                               DWORD(ip.size() * sizeof(wchar_t))))
        return httpError("pin");
    if (!routeValid())
        return failed("Network changed before request");
    if ((history && parent.expired()) || (cancelled && cancelled())) {
        lastError = "Request cancelled";
        return {};
    }
    const wchar_t* headers = L"Accept: application/json\r\nContent-Type: application/json; charset=utf-8\r\n";
    auto size = DWORD(body.size());
    if (!WinHttpSendRequest(request.get(), headers, DWORD(-1), size ? const_cast<char*>(body.data()) : nullptr,
                            size, size, 0))
        return httpError("send", true);
    if (!WinHttpReceiveResponse(request.get(), nullptr))
        return httpError("receive", true);
    if (!checkEndpoint(request.get(), route) || !routeValid())
        return failed("Connection does not match the selected network");
    DWORD status = 0;
    DWORD length = sizeof(status);
    if (!WinHttpQueryHeaders(request.get(), WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER, nullptr,
                             &status, &length, nullptr))
        return httpError("headers");
    Response response{int(status), {}};
    char buffer[8192];
    for (;;) {
        if (history && (parent.expired() || (cancelled && cancelled())))
            return {};
        DWORD read = 0;
        if (!WinHttpReadData(request.get(), buffer, sizeof(buffer), &read))
            return httpError("read", status >= 200 && status < 300);
        if (!read)
            break;
        if (response.body.size() + read > 2 * 1024 * 1024)
            return failed("API response too large");
        response.body.append(buffer, read);
    }
    lastError.clear();
    return response;
}

} // namespace quota
