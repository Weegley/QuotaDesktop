#include "platform.h"
#include <windows.h>
#include <wlanapi.h>
#include <shlwapi.h>
#include <xmllite.h>
#include <wrl/client.h>
#include <algorithm>
#include <array>
#include <charconv>
#include <set>
#include <string_view>

namespace quota {
namespace {
using Microsoft::WRL::ComPtr;
struct FreeWlan {
    void operator()(void* p) const { WlanFreeMemory(p); }
};
struct CloseWlan {
    void operator()(HANDLE h) const { WlanCloseHandle(h, nullptr); }
};

std::string decode(const std::wstring& hex, const std::wstring& name, bool hasHex) {
    std::string result;
    if (hasHex) {
        if (hex.empty() || hex.size() > 64 || hex.size() % 2)
            return {};
        for (size_t i = 0; i < hex.size(); i += 2) {
            if (hex[i] > 127 || hex[i + 1] > 127)
                return {};
            char pair[] = {char(hex[i]), char(hex[i + 1])};
            unsigned byte = 0;
            auto parsed = std::from_chars(pair, pair + 2, byte, 16);
            if (parsed.ec != std::errc{} || parsed.ptr != pair + 2)
                return {};
            result.push_back(char(byte));
        }
    } else {
        char bytes[32];
        if (name.empty() || name.size() > 32)
            return {};
        auto len = WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, name.data(), int(name.size()), bytes, 32,
                                       nullptr, nullptr);
        if (!len)
            return {};
        result.assign(bytes, len);
    }
    if (result.find('\0') != std::string::npos ||
        !MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, result.data(), int(result.size()), nullptr, 0))
        return {};
    return result;
}
} // namespace

// The root name may be an alias. Only SSIDConfig/SSID describes the actual network.
std::vector<std::string> profileSsids(const wchar_t* xml, bool& exact) {
    exact = false;
    unsigned count = 0;
    bool prefix = false;
    if (!xml)
        return {};
    const size_t length = wcslen(xml);
    if (!length || length > 1024 * 1024)
        return {};
    ComPtr<IStream> stream;
    stream.Attach(SHCreateMemStream(reinterpret_cast<const BYTE*>(xml), UINT(length * sizeof(wchar_t))));
    ComPtr<IXmlReader> reader;
    if (!stream ||
        FAILED(CreateXmlReader(__uuidof(IXmlReader), reinterpret_cast<void**>(reader.GetAddressOf()), nullptr)) ||
        FAILED(reader->SetProperty(XmlReaderProperty_DtdProcessing, DtdProcessing_Prohibit)) ||
        FAILED(reader->SetInput(stream.Get())))
        return {};
    std::vector<std::string> result;
    std::array<std::wstring, 4> path{};
    std::wstring name, hex;
    bool hasHex = false;
    XmlNodeType type;
    HRESULT hr;
    while ((hr = reader->Read(&type)) == S_OK) {
        UINT depth = 0;
        if (FAILED(reader->GetDepth(&depth)))
            return {};
        if (type == XmlNodeType_Element && depth < path.size()) {
            const wchar_t *tag = nullptr, *ns = nullptr;
            if (FAILED(reader->GetLocalName(&tag, nullptr)) || FAILED(reader->GetNamespaceUri(&ns, nullptr)))
                return {};
            if (std::wstring_view(tag) == L"SSIDPrefix")
                prefix = true;
            if (depth == 2 && std::wstring_view(tag) == L"SSID")
                ++count;
            path[depth] =
                ns && std::wstring_view(ns) == L"http://www.microsoft.com/networking/WLAN/profile/v1" ? tag : L"";
            if (depth == 2) {
                hex.clear();
                name.clear();
                hasHex = false;
            }
            if (depth == 3 && path[3] == L"hex")
                hasHex = true;
        }
        if (path[0] != L"WLANProfile" || path[1] != L"SSIDConfig" || path[2] != L"SSID")
            continue;
        if (depth == 4 &&
            (type == XmlNodeType_Text || type == XmlNodeType_CDATA || type == XmlNodeType_Whitespace)) {
            const wchar_t* text = nullptr;
            if (FAILED(reader->GetValue(&text, nullptr)))
                return {};
            if (path[3] == L"hex")
                hex += text;
            if (path[3] == L"name")
                name += text;
        }
        if (type == XmlNodeType_EndElement) {
            const wchar_t* tag = nullptr;
            if (FAILED(reader->GetLocalName(&tag, nullptr)))
                return {};
            if (std::wstring_view(tag) != L"SSID")
                continue;
            auto value = decode(hex, name, hasHex);
            if (!value.empty())
                result.push_back(std::move(value));
            path[2].clear();
        }
    }
    if (hr != S_FALSE)
        return {};
    exact = !prefix && count == 1 && result.size() == 1;
    return result;
}

static WifiProfiles readWifiProfiles(const std::string& adapterId, const std::string& requested,
                                     std::wstring& match) {
    WifiProfiles out;
    // No scans, current-connection queries or location-sensitive MSM subscription.
    HANDLE handle = nullptr;
    DWORD version = 0;
    out.error = WlanOpenHandle(2, nullptr, &version, &handle);
    if (out.error)
        return out;
    std::unique_ptr<void, CloseWlan> session(handle);
    PWLAN_INTERFACE_INFO_LIST raw = nullptr;
    out.error = WlanEnumInterfaces(handle, nullptr, &raw);
    if (out.error)
        return out;
    std::unique_ptr<WLAN_INTERFACE_INFO_LIST, FreeWlan> adapters(raw);
    std::set<std::string> names;
    bool matched = false;
    for (DWORD i = 0; i < raw->dwNumberOfItems; ++i) {
        auto& guid = raw->InterfaceInfo[i].InterfaceGuid;
        wchar_t text[40]{};
        if (!StringFromGUID2(guid, text, 40))
            continue;
        if (!adapterId.empty() && std::wstring(adapterId.begin(), adapterId.end()) != text)
            continue;
        matched = true;
        PWLAN_PROFILE_INFO_LIST items = nullptr;
        auto error = WlanGetProfileList(handle, &guid, nullptr, &items);
        if (error) {
            out.error = error;
            continue;
        }
        std::unique_ptr<WLAN_PROFILE_INFO_LIST, FreeWlan> profiles(items);
        for (DWORD j = 0; j < items->dwNumberOfItems; ++j) {
            LPWSTR xml = nullptr;
            DWORD flags = 0; // Never request plaintext key material.
            error = WlanGetProfile(handle, &guid, items->ProfileInfo[j].strProfileName, nullptr, &xml, &flags,
                                   nullptr);
            if (error) {
                ++out.skipped;
                out.error = error;
                continue;
            }
            std::unique_ptr<wchar_t, FreeWlan> data(xml);
            bool exact;
            auto entries = profileSsids(xml, exact);
            if (!requested.empty() && std::find(entries.begin(), entries.end(), requested) != entries.end()) {
                if (!exact || !match.empty()) {
                    out.error = ERROR_INVALID_DATA;
                    return out;
                }
                match = items->ProfileInfo[j].strProfileName;
            }
            if (entries.empty())
                ++out.skipped;
            names.insert(entries.begin(), entries.end());
        }
    }
    if (!matched)
        out.error = ERROR_NOT_FOUND;
    out.names.assign(names.begin(), names.end());
    return out;
}
WifiProfiles wifiProfiles(const std::string& adapterId) {
    std::wstring unused;
    return readWifiProfiles(adapterId, {}, unused);
}

std::wstring wifiReconnectProfile(const std::string& adapterId, const std::string& ssid) {
    if (adapterId.empty() || ssid.empty())
        return {};
    std::wstring match;
    auto list = readWifiProfiles(adapterId, ssid, match);
    if (list.error || list.skipped)
        return {};
    return match;
}
} // namespace quota
