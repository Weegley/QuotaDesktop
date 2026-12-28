#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#include <iphlpapi.h>
#include <objbase.h>
#include <roapi.h>
#include <wcmapi.h>
#include <winrt/Windows.Foundation.Collections.h>
#include <winrt/Windows.Networking.Connectivity.h>

#include "metered.h"
#include "platform.h"
#include <memory>
#include <algorithm>
#include <string_view>
#include <utility>

namespace quota {
namespace {
using namespace winrt::Windows::Networking::Connectivity;

std::string guidText(const GUID& guid) {
    wchar_t text[40]{};
    return guid != GUID_NULL && StringFromGUID2(guid, text, 40) ? winrt::to_string(text) : std::string{};
}

bool parseGuid(const std::string& text, GUID& id) {
    return text.size() == 38 && text.front() == '{' && text.back() == '}' &&
           SUCCEEDED(CLSIDFromString(std::wstring(text.begin(), text.end()).c_str(), &id)) && guidText(id) == text;
}

DWORD errorCode(HRESULT hr) {
    return HRESULT_FACILITY(hr) == FACILITY_WIN32 ? HRESULT_CODE(hr) : ERROR_GEN_FAILURE;
}

DWORD costLevel(NetworkCostType type) {
    switch (type) {
    case NetworkCostType::Unrestricted:
        return WCM_CONNECTION_COST_UNRESTRICTED;
    case NetworkCostType::Fixed:
        return WCM_CONNECTION_COST_FIXED;
    case NetworkCostType::Variable:
        return WCM_CONNECTION_COST_VARIABLE;
    default:
        return WCM_CONNECTION_COST_UNKNOWN;
    }
}

std::string exactName(std::wstring_view value) {
    if (value.empty() || value.size() >= WCM_MAX_PROFILE_NAME || value.find(L'\0') != std::wstring_view::npos)
        return {};
    auto utf8 = winrt::to_string(value);
    // Lossy conversion could select another profile when this name is written back.
    return std::wstring_view(winrt::to_hstring(utf8)) == value ? utf8 : std::string{};
}

DWORD readConnection(const GUID& id, MeteredState& state) {
    MIB_IF_ROW2 row{};
    if (auto error = ConvertInterfaceGuidToLuid(&id, &row.InterfaceLuid))
        return error;
    if (auto error = GetIfEntry2(&row))
        return error;
    const bool wifi = row.Type == IF_TYPE_IEEE80211;
    if (!row.InterfaceAndOperStatusFlags.HardwareInterface || (!wifi && row.Type != IF_TYPE_ETHERNET_CSMACD))
        return ERROR_NOT_SUPPORTED;
    if (row.OperStatus != IfOperStatusUp || row.InterfaceGuid != id)
        return ERROR_NOT_CONNECTED;

    ConnectionProfile active{nullptr};
    for (const auto& profile : NetworkInformation::GetConnectionProfiles()) {
        const auto adapter = profile.NetworkAdapter();
        if (!adapter || adapter.NetworkAdapterId() != winrt::guid{id} ||
            profile.GetNetworkConnectivityLevel() == NetworkConnectivityLevel::None)
            continue;
        if (active || profile.IsWlanConnectionProfile() != wifi || profile.IsWwanConnectionProfile())
            return ERROR_INVALID_DATA;
        active = profile;
    }
    if (!active)
        return ERROR_NOT_CONNECTED;
    const auto adapter = active.NetworkAdapter();
    const auto network = adapter ? adapter.NetworkItem() : NetworkItem{nullptr};
    if (!network || (state.network = guidText(network.NetworkId())).empty())
        return ERROR_NOT_CONNECTED;

    // A display name may be an alias. Resolve the one saved WLAN profile for
    // this SSID without scanning or requesting location-sensitive WLAN data.
    std::wstring name;
    if (wifi) {
        const auto details = active.WlanConnectionProfileDetails();
        if (!details)
            return ERROR_NOT_FOUND;
        name = wifiReconnectProfile(state.adapter, exactName(details.GetConnectedSsid()));
    } else {
        name = active.ProfileName();
    }
    state.profile = exactName(name);
    if (state.profile.empty())
        return ERROR_NOT_FOUND;
    DWORD size = 0;
    BYTE* data = nullptr;
    auto error = WcmQueryProperty(&id, name.c_str(), wcm_intf_property_connection_cost, nullptr, &size, &data);
    std::unique_ptr<BYTE, decltype(&WcmFreeMemory)> buffer(data, WcmFreeMemory);
    if (error)
        return error;
    if (!data || size < sizeof(WCM_CONNECTION_COST_DATA))
        return ERROR_INVALID_DATA;
    const auto& cost = *reinterpret_cast<const WCM_CONNECTION_COST_DATA*>(data);
    state.cost = cost.ConnectionCost;
    state.source = cost.CostSource;
    // WCM can return a default even for nonexistent profiles. Fail closed if
    // the active network reports a different cost, e.g. during a transition.
    auto level = costLevel(active.GetConnectionCost().NetworkCostType());
    if (level == WCM_CONNECTION_COST_UNKNOWN)
        return ERROR_NOT_SUPPORTED;
    return level == (state.cost & 0xffff) ? ERROR_SUCCESS : ERROR_RETRY;
}

DWORD writeCost(const MeteredState& target) {
    GUID id{};
    if (!parseGuid(target.adapter, id))
        return ERROR_INVALID_PARAMETER;
    const auto name = winrt::to_hstring(target.profile);
    const WCM_CONNECTION_COST_DATA data{target.cost, static_cast<WCM_CONNECTION_COST_SOURCE>(target.source)};
    return WcmSetProperty(&id, name.c_str(), wcm_intf_property_connection_cost, nullptr, sizeof(data),
                          reinterpret_cast<const BYTE*>(&data));
}

bool writable(const MeteredState& state) {
    // Do not override Group Policy or operator settings, or write back
    // dynamic status flags such as roaming and approaching a data limit.
    return (state.source == WCM_CONNECTION_COST_SOURCE_DEFAULT ||
            state.source == WCM_CONNECTION_COST_SOURCE_USER) &&
           (state.cost == WCM_CONNECTION_COST_UNRESTRICTED || state.cost == WCM_CONNECTION_COST_FIXED ||
            state.cost == WCM_CONNECTION_COST_VARIABLE);
}
} // namespace

bool isMetered(const MeteredState& state) {
    auto level = state.cost & 0xffff;
    return level == WCM_CONNECTION_COST_FIXED || level == WCM_CONNECTION_COST_VARIABLE;
}

bool sameMeteredNetwork(const MeteredState& a, const MeteredState& b) {
    return !a.adapter.empty() && !a.network.empty() && !a.profile.empty() && a.adapter == b.adapter &&
           a.network == b.network && a.profile == b.profile;
}

DWORD queryMetered(const std::string& adapter, MeteredState& state) {
    MeteredState current;
    current.adapter = adapter;
    state = {};
    GUID id{};
    if (!parseGuid(current.adapter, id))
        return ERROR_INVALID_PARAMETER;
    HRESULT hr = RoInitialize(RO_INIT_MULTITHREADED);
    if (hr == RPC_E_CHANGED_MODE)
        hr = RoInitialize(RO_INIT_SINGLETHREADED);
    if (FAILED(hr))
        return errorCode(hr);
    struct Apartment {
        ~Apartment() { RoUninitialize(); }
    } apartment;
    try {
        if (auto error = readConnection(id, current))
            return error;
        state = std::move(current);
        return ERROR_SUCCESS;
    } catch (const winrt::hresult_error& e) {
        return errorCode(e.code());
    }
}

std::wstring metered_detail::wifiCostArguments(const MeteredState& target, const std::wstring& alias) {
    if (!writable(target))
        return {};
    auto safe = [](const std::wstring& name) {
        return !name.empty() && name.size() < 256 && name.front() != L' ' && name.back() != L' ' &&
               name.find_first_of(L"\"\\*?") == name.npos &&
               std::none_of(name.begin(), name.end(), [](wchar_t c) { return c < 32; });
    };
    const auto profile = std::wstring(winrt::to_hstring(target.profile));
    if (!safe(profile) || !safe(alias))
        return {};
    const auto cost = target.source == WCM_CONNECTION_COST_SOURCE_DEFAULT ? L"default"
                      : target.cost == WCM_CONNECTION_COST_FIXED          ? L"fixed"
                      : target.cost == WCM_CONNECTION_COST_VARIABLE       ? L"variable"
                                                                          : L"unrestricted";
    return L"wlan set profileparameter name=\"" + profile + L"\" interface=\"" + alias + L"\" cost=" + cost;
}

static DWORD writeWifiCost(const MeteredState& target) {
    GUID guid{};
    MIB_IF_ROW2 row{};
    if (!parseGuid(target.adapter, guid) || ConvertInterfaceGuidToLuid(&guid, &row.InterfaceLuid) ||
        GetIfEntry2(&row) || row.InterfaceGuid != guid || row.OperStatus != IfOperStatusUp)
        return ERROR_NOT_CONNECTED;
    if (row.Type != IF_TYPE_IEEE80211 || !row.InterfaceAndOperStatusFlags.HardwareInterface)
        return ERROR_RETRY;
    NET_LUID verified{};
    if (ConvertInterfaceAliasToLuid(row.Alias, &verified) != NO_ERROR || verified.Value != row.InterfaceLuid.Value)
        return ERROR_NETWORK_UNREACHABLE;
    auto args = metered_detail::wifiCostArguments(target, row.Alias);
    if (args.empty())
        return ERROR_INVALID_NAME;

    // Use the Windows binary directly, with no shell or inherited handles.
    wchar_t directory[MAX_PATH]{};
    UINT n = GetSystemDirectoryW(directory, MAX_PATH);
    if (!n || n >= MAX_PATH)
        return ERROR_PATH_NOT_FOUND;
    const auto image = std::wstring(directory) + L"\\netsh.exe";
    auto command = L"\"" + image + L"\" " + args;
    PROCESS_INFORMATION child{};
    STARTUPINFOW startup{};
    startup.cb = sizeof(startup);
    if (!CreateProcessW(image.c_str(), command.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW, nullptr,
                        directory, &startup, &child))
        return GetLastError();
    CloseHandle(child.hThread);
    auto wait = WaitForSingleObject(child.hProcess, 3000);
    DWORD error = ERROR_SUCCESS, code = 0;
    if (wait != WAIT_OBJECT_0) {
        error = wait == WAIT_TIMEOUT ? ERROR_TIMEOUT : GetLastError();
        TerminateProcess(child.hProcess, error);
    } else if (!GetExitCodeProcess(child.hProcess, &code))
        error = GetLastError();
    else if (code)
        error = ERROR_WRITE_FAULT;
    CloseHandle(child.hProcess);
    return error;
}

DWORD metered_detail::update(const MeteredState& original, bool enable, const Read& read, const Write& write,
                             const Write& fallback) {
    MeteredState current;
    if (auto error = read(original.adapter, current))
        return error;
    if (!sameMeteredNetwork(original, current))
        return ERROR_NETWORK_UNREACHABLE;
    if (enable ? isMetered(current) : current == original)
        return ERROR_SUCCESS;
    if (!writable(current) || !writable(original))
        return ERROR_ACCESS_DENIED;

    auto target = original;
    if (enable && !isMetered(original)) {
        target.cost = WCM_CONNECTION_COST_FIXED;
        target.source = WCM_CONNECTION_COST_SOURCE_USER;
    }
    if (auto error = write(target))
        return error;
    MeteredState after;
    if (auto error = read(original.adapter, after))
        return error;
    if (!sameMeteredNetwork(original, after))
        return ERROR_NETWORK_UNREACHABLE;
    auto applied = [&] { return enable ? isMetered(after) : after == target; };
    if (applied())
        return ERROR_SUCCESS;
    // WCM can report success without changing the saved WLAN profile. Only retry
    // an unchanged, writable binding. Never override a policy, denial or network change.
    if (!fallback || after != current)
        return ERROR_RETRY;
    if (auto error = fallback(target))
        return error;
    if (auto error = read(original.adapter, after))
        return error;
    if (!sameMeteredNetwork(original, after))
        return ERROR_NETWORK_UNREACHABLE;
    return applied() ? ERROR_SUCCESS : ERROR_RETRY;
}

DWORD setMetered(const MeteredState& original, bool enable) {
    return metered_detail::update(original, enable, queryMetered, writeCost, writeWifiCost);
}
} // namespace quota
