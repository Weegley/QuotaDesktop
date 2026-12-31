#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#include <roapi.h>
#include <thread>
#include <bit>
#include <mutex>
#include <optional>
#include <iphlpapi.h>
#include <winrt/Windows.Foundation.Collections.h>
#include <winrt/Windows.Networking.Connectivity.h>
#include <winrt/Windows.Networking.NetworkOperators.h>
#include "hotspot.h"
#include <algorithm>
#include <array>
#include <ctime>
#include <memory>
#include <utility>

namespace quota {
namespace {
using Mac = std::array<unsigned char, 6>;
std::optional<Mac> parseMac(const winrt::hstring& text) {
    Mac result{};
    size_t n = 0;
    for (wchar_t c : text) {
        if (c == ':' || c == '-')
            continue;
        const int digit = c >= '0' && c <= '9'   ? c - '0'
                          : c >= 'a' && c <= 'f' ? c - 'a' + 10
                          : c >= 'A' && c <= 'F' ? c - 'A' + 10
                                                 : -1;
        if (digit < 0 || n >= 12)
            return {};
        result[n / 2] = static_cast<unsigned char>(result[n / 2] * 16 + digit);
        ++n;
    }
    if (n != 12 || result == Mac{} || (result[0] & 1))
        return {};
    return result;
}
bool up(const MIB_IF_ROW2& row) {
    auto flags = row.InterfaceAndOperStatusFlags;
    return row.OperStatus == IfOperStatusUp && !flags.NotMediaConnected && !flags.Paused && !flags.LowPower &&
           !flags.FilterInterface;
}
} // namespace
using namespace hotspot_detail;
// The worker may be the last MTA thread when an adapter goes offline. Static
// WinRT factory caches can outlive that apartment and point into an unloaded DLL.
// Resolve both factories without caching and release them before RoUninitialize.
template <typename Class, typename Interface> Interface localFactory() {
    winrt::hresult_error error;
    auto factory = winrt::try_get_activation_factory<Class, Interface>(error);
    if (!factory)
        throw error;
    return factory;
}

std::optional<Link> discover(const GUID& id) {
    using namespace winrt::Windows::Networking::Connectivity;
    using namespace winrt::Windows::Networking::NetworkOperators;
    auto profile = localFactory<NetworkInformation, INetworkInformationStatics>().GetInternetConnectionProfile();
    if (!profile || !profile.NetworkAdapter() || profile.NetworkAdapter().NetworkAdapterId() != winrt::guid{id})
        return {};
    auto tether = localFactory<NetworkOperatorTetheringManager, INetworkOperatorTetheringManagerStatics2>()
                      .CreateFromConnectionProfile(profile);
    if (tether.TetheringOperationalState() != TetheringOperationalState::On || !tether.ClientCount())
        return {};
    MIB_IPNET_TABLE2* raw = nullptr;
    if (GetIpNetTable2(AF_INET, &raw))
        return {};
    std::unique_ptr<MIB_IPNET_TABLE2, decltype(&FreeMibTable)> neighbors(raw, FreeMibTable);
    MIB_IF_ROW2 lan{}, wan{};
    Link link;
    for (auto client : tether.GetTetheringClients()) {
        auto mac = parseMac(client.MacAddress());
        if (!mac)
            continue;
        for (ULONG i = 0; i < raw->NumEntries; ++i) {
            const auto& peer = raw->Table[i];
            if (peer.PhysicalAddressLength != mac->size() || peer.State <= NlnsIncomplete ||
                !std::equal(mac->begin(), mac->end(), peer.PhysicalAddress))
                continue;
            if (lan.InterfaceLuid.Value && lan.InterfaceLuid.Value != peer.InterfaceLuid.Value)
                return {};
            lan.InterfaceLuid = peer.InterfaceLuid;
            link.clients.push_back(peer.Address.Ipv4.sin_addr.s_addr);
        }
    }
    if (!lan.InterfaceLuid.Value || ConvertInterfaceGuidToLuid(&id, &wan.InterfaceLuid) || GetIfEntry2(&wan) ||
        GetIfEntry2(&lan) || !up(wan) || !up(lan) || !wan.InterfaceAndOperStatusFlags.HardwareInterface ||
        lan.InterfaceAndOperStatusFlags.HardwareInterface || lan.Type != IF_TYPE_IEEE80211 ||
        wan.InterfaceGuid != id)
        return {};
    link.uplink = wan.InterfaceLuid.Value;
    link.downstream = lan.InterfaceLuid.Value;
    PMIB_UNICASTIPADDRESS_TABLE table = nullptr;
    if (GetUnicastIpAddressTable(AF_INET, &table))
        return {};
    std::unique_ptr<MIB_UNICASTIPADDRESS_TABLE, decltype(&FreeMibTable)> guard(table, FreeMibTable);
    for (ULONG i = 0; i < table->NumEntries; ++i) {
        const auto& row = table->Table[i];
        if (row.InterfaceLuid.Value != link.downstream || row.DadState != IpDadStatePreferred)
            continue;
        if (link.bindIp)
            return {};
        link.bindIp = row.Address.Ipv4.sin_addr.s_addr;
    }
    if (!link.bindIp)
        return {};
    return link;
}
// PktMon v1 on Windows 11 reports 40 metadata bytes. Never read into
// the frame, even if a different version changes the metadata layout.
std::int64_t hotspot_detail::packetSecond(std::span<const unsigned char> metadata, std::int64_t now) {
    if (metadata.size() != 40 && metadata.size() != 48)
        return 0;
    uint64_t stamp{};
    memcpy(&stamp, metadata.data() + metadata.size() - sizeof(stamp), sizeof(stamp));
    constexpr uint64_t epoch = 116444736000000000ULL;
    if (stamp < epoch)
        return 0;
    auto second = static_cast<int64_t>((stamp - epoch) / 10000000);
    return second >= now - 60 && second <= now + 1 ? second : 0;
}
bool hotspot_detail::remoteAddress(std::uint32_t ip) {
    auto n = ntohl(ip);
    return (n >> 24) && (n >> 24) != 127 && (n >> 16) != 0xa9fe && (n >> 24) < 224;
}
Header hotspot_detail::classify(std::span<const unsigned char> p, const Link& link) {
    if (p.size() < 20 || p[0] >> 4 != 4 || (p[0] & 15) < 5)
        return {};
    unsigned len = unsigned(p[2]) * 256 + p[3];
    if (len < (p[0] & 15u) * 4)
        return {};
    uint32_t src{}, dst{};
    memcpy(&src, p.data() + 12, 4);
    memcpy(&dst, p.data() + 16, 4);
    auto client = [&](uint32_t ip) {
        return std::find(link.clients.begin(), link.clients.end(), ip) != link.clients.end();
    };
    bool down = client(dst);
    if (client(src) == down)
        return {};
    return {down ? src : dst, len, down};
}
Header hotspot_detail::frame(std::span<const unsigned char> bytes, const Link& link, unsigned type,
                             unsigned direction, unsigned edge) {
    if (type == 1) {
        if (bytes.size() < 14 || bytes[12] != 8 || bytes[13] != 0)
            return {};
        bytes = bytes.subspan(14);
    } else if (type == 2) {
        if (bytes.size() < 24 || (bytes[0] & 12) != 8)
            return {};
        size_t n = 24 + ((bytes[1] & 3) == 3 ? 6 : 0) + ((bytes[0] & 128) ? 2 : 0);
        if (bytes.size() < n + 8 || bytes[n] != 170 || bytes[n + 1] != 170 || bytes[n + 2] != 3 ||
            bytes[n + 6] != 8 || bytes[n + 7] != 0)
            return {};
        bytes = bytes.subspan(n + 8);
    } else if (type != 3) {
        return {};
    }
    auto p = classify(bytes, link);
    // Observe exactly one NIC edge, never another copy from higher layers.
    if (!p.bytes || direction != (p.download ? 4u : 3u) || edge != 1)
        return {};
    return p;
}
static bool external(const Link& link, uint32_t ip) {
    if (!remoteAddress(ip) || ip == link.bindIp)
        return false;
    SOCKADDR_INET target{}, source{};
    target.Ipv4.sin_family = AF_INET;
    target.Ipv4.sin_addr.s_addr = ip;
    MIB_IPFORWARD_ROW2 route{};
    DWORD index{};
    if (GetBestInterfaceEx(reinterpret_cast<sockaddr*>(&target), &index) ||
        GetBestRoute2(nullptr, index, nullptr, &target, 0, &route, &source))
        throw E_FAIL;
    return route.InterfaceLuid.Value == link.uplink && route.NextHop.Ipv4.sin_addr.s_addr && !route.Loopback;
}

// PktMonApi v1 (Windows 11). The SDK provides no import library or header.
// https://learn.microsoft.com/windows/win32/pktmon/pktmon-reference
namespace {
struct Source {
    DWORD kind;
    wchar_t text[192];
    DWORD id, secondary, parent, flags;
    DWORD padding;
    BYTE detail[16];
};
static_assert(sizeof(Source) == 424 && offsetof(Source, detail) == 408);
struct Sources {
    DWORD count;
    const Source* entries[1];
};
struct Data {
    const BYTE* bytes;
    DWORD size, metadata, offset, length, missedWrite, missedRead;
};
struct Config {
    void* context;
    void(CALLBACK* event)(void*, const void*, UINT);
    void(CALLBACK* data)(void*, const Data*);
    USHORT multiplier, truncate;
};
struct ApiModule {
    HMODULE dll = LoadLibraryExW(L"PktMonApi.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
    HANDLE driver{}, session{}, stream{};
    ~ApiModule() {
        if (dll)
            FreeLibrary(dll);
    }
};
struct Stream : ApiModule {
    template <typename F> F load(const char* name) {
        FARPROC p = dll ? GetProcAddress(dll, name) : nullptr;
        if (!p)
            throw HRESULT_FROM_WIN32(ERROR_PROC_NOT_FOUND);
        return std::bit_cast<F>(p);
    }
    void(WINAPI* uninit)(HANDLE) = load<decltype(uninit)>("PacketMonitorUninitialize");
    void(WINAPI* closeSession)(HANDLE) = load<decltype(closeSession)>("PacketMonitorCloseSessionHandle");
    void(WINAPI* closeStream)(HANDLE) = load<decltype(closeStream)>("PacketMonitorCloseRealtimeStream");
    HRESULT(WINAPI* activate)(HANDLE, BOOLEAN) = load<decltype(activate)>("PacketMonitorSetSessionActive");
    ~Stream() {
        if (session)
            activate(session, FALSE);
        if (stream)
            closeStream(stream);
        if (session)
            closeSession(session);
        if (driver)
            uninit(driver);
    }
    void open(const Link& link, Config cfg) {
        auto check = [](HRESULT hr) {
            if (FAILED(hr))
                throw hr;
        };
        check(load<HRESULT(WINAPI*)(UINT, void*, HANDLE*)>("PacketMonitorInitialize")(0x10000, nullptr, &driver));
        auto enumerate = load<HRESULT(WINAPI*)(HANDLE, UINT, BOOLEAN, SIZE_T, SIZE_T*, Sources*)>(
            "PacketMonitorEnumDataSources");
        SIZE_T size{};
        check(enumerate(driver, 1, FALSE, 0, &size, nullptr));
        if (size < sizeof(Sources) || size > 4194304)
            throw E_UNEXPECTED;
        std::vector<BYTE> buffer(size);
        auto sources = reinterpret_cast<Sources*>(buffer.data());
        check(enumerate(driver, 1, FALSE, buffer.size(), &size, sources));
        MIB_IF_ROW2 lan{};
        lan.InterfaceLuid.Value = link.downstream;
        if (GetIfEntry2(&lan) || lan.PhysicalAddressLength != 6)
            throw E_FAIL;
        const Source* selected = nullptr;
        if (sources->count > (buffer.size() - offsetof(Sources, entries)) / sizeof(void*))
            throw E_UNEXPECTED;
        for (ULONG i = 0; i < sources->count; ++i) {
            auto s = sources->entries[i];
            if (reinterpret_cast<uintptr_t>(s) - reinterpret_cast<uintptr_t>(buffer.data()) >
                buffer.size() - sizeof(Source))
                throw E_UNEXPECTED;
            if (s->kind == 1 && (s->flags & 8) && !memcmp(lan.PhysicalAddress, s->detail, 6)) {
                if (selected)
                    throw E_UNEXPECTED;
                selected = s;
            }
        }
        if (!selected)
            throw HRESULT_FROM_WIN32(ERROR_NOT_FOUND);
        auto name = L"QuotaDesktop-Hotspot-" + std::to_wstring(GetCurrentProcessId());
        check(load<HRESULT(WINAPI*)(HANDLE, LPCWSTR, HANDLE*)>("PacketMonitorCreateLiveSession")(
            driver, name.c_str(), &session));
        check(load<HRESULT(WINAPI*)(HANDLE, const Source*)>("PacketMonitorAddSingleDataSourceToSession")(
            session, selected));
        check(load<HRESULT(WINAPI*)(HANDLE, const Config*, HANDLE*)>("PacketMonitorCreateRealtimeStream")(
            driver, &cfg, &stream));
        check(load<HRESULT(WINAPI*)(HANDLE, HANDLE)>("PacketMonitorAttachOutputToSession")(session, stream));
        check(activate(session, TRUE));
    }
};
} // namespace
struct HotspotCapture::State {
    std::mutex mutex;
    Link link;
    std::map<uint32_t, bool> routes;
    HotspotSeconds seconds;
    ULONG error = 0;
    std::unique_ptr<Stream> stream;
    bool failed = false;
    static void CALLBACK event(void* ctx, const void*, UINT kind) noexcept {
        if (kind == 2) {
            auto& self = *static_cast<State*>(ctx);
            std::lock_guard lock(self.mutex);
            self.failed = true;
            self.error = ERROR_CONNECTION_ABORTED;
        }
    }
    static void CALLBACK data(void* ctx, const Data* d) noexcept {
        auto& self = *static_cast<State*>(ctx);
        std::lock_guard lock(self.mutex);
        try {
            if (d->missedRead || d->missedWrite)
                self.error = ERROR_BUFFER_OVERFLOW;
            if (d->offset > d->size || d->metadata > d->offset || d->offset - d->metadata < 40)
                throw E_UNEXPECTED;
            auto meta = d->bytes + d->metadata;
            // Drop notifications are not successful transfers.
            const auto drop = meta + (d->offset - d->metadata == 40 ? 20 : 24);
            if (drop[0] || drop[1] || drop[2] || drop[3])
                return;
            std::span<const BYTE> bytes(d->bytes + d->offset, (std::min)(d->length, d->size - d->offset));
            if (meta[14] < 1 || meta[14] > 3) {
                self.error = ERROR_NOT_SUPPORTED;
                return;
            }
            auto p = frame(bytes, self.link, meta[14], meta[12], meta[18]);
            if (!p.bytes)
                return;
            if (self.routes.size() >= 2048)
                self.routes.clear();
            auto it = self.routes.find(p.remote);
            if (it == self.routes.end())
                it = self.routes.emplace(p.remote, external(self.link, p.remote)).first;
            auto at = packetSecond({meta, d->offset - d->metadata}, std::time(nullptr));
            if (!at)
                throw E_UNEXPECTED;
            auto& v = self.seconds[at];
            if (it->second)
                (p.download ? v.rx : v.tx) += p.bytes;
            else
                (p.download ? v.localRx : v.localTx) += p.bytes;
        } catch (HRESULT hr) {
            self.error = ULONG(hr);
        } catch (...) {
            self.error = ERROR_OUTOFMEMORY;
        }
    }
    void refresh(const GUID& id) {
        bool restart;
        {
            std::lock_guard lock(mutex);
            restart = std::exchange(failed, false);
        }
        if (restart)
            stream.reset();
        auto next = discover(id);
        if (!next || next->downstream != link.downstream || next->bindIp != link.bindIp)
            stream.reset();
        if (!next)
            return;
        {
            std::lock_guard lock(mutex);
            link = std::move(*next);
            routes.clear();
        }
        if (!stream) {
            auto pending = std::make_unique<Stream>();
            pending->open(link, {this, event, data, 8, 64});
            stream = std::move(pending);
        }
    }
    std::jthread worker;
    explicit State(GUID id)
        : worker([this, id](std::stop_token token) {
              if (FAILED(RoInitialize(RO_INIT_MULTITHREADED)))
                  return;
              while (!token.stop_requested()) {
                  HRESULT hr = S_OK;
                  try {
                      refresh(id);
                  } catch (HRESULT e) {
                      hr = e;
                  } catch (const winrt::hresult_error& e) {
                      if (stream)
                          hr = e.code();
                  } catch (...) {
                      hr = E_FAIL;
                  }
                  // The optional v1 API is absent on older Windows releases.
                  // Unsupported capture is not a loss in the separate app ETW trace.
                  if (hr == HRESULT_FROM_WIN32(ERROR_PROC_NOT_FOUND) ||
                      hr == HRESULT_FROM_WIN32(ERROR_REVISION_MISMATCH))
                      break;
                  if (FAILED(hr))
                      stream.reset();
                  {
                      std::lock_guard lock(mutex);
                      if (FAILED(hr))
                          error = ULONG(hr);
                  }
                  for (int i = 0; i < (stream ? 10 : 30) && !token.stop_requested(); ++i)
                      Sleep(100);
              }
              stream.reset();
              RoUninitialize();
          }) {}
};
HotspotCapture::HotspotCapture(const GUID& id) : state(std::make_unique<State>(id)) {
}
HotspotCapture::~HotspotCapture() = default;
void HotspotCapture::stop() {
    state->worker.request_stop();
    state->worker.join();
}
HotspotSeconds HotspotCapture::drain(unsigned long& error) {
    std::lock_guard lock(state->mutex);
    error = std::exchange(state->error, 0);
    return std::exchange(state->seconds, {});
}
} // namespace quota
