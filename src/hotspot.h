#pragma once
#include <cstdint>
#include <map>
#include <memory>
#include <span>
#include <vector>

struct _GUID;
namespace quota {
struct HotspotBytes {
    std::uint64_t rx{}, tx{}, localRx{}, localTx{};
};
using HotspotSeconds = std::map<std::int64_t, HotspotBytes>;
namespace hotspot_detail {
// IPv4 addresses in network byte order. Only IP headers are inspected.
struct Link {
    std::uint64_t uplink{}, downstream{};
    std::uint32_t bindIp{};
    std::vector<std::uint32_t> clients;
};
struct Header {
    std::uint32_t remote{};
    unsigned bytes{};
    bool download{};
};
Header classify(std::span<const unsigned char> packet, const Link& link);
Header frame(std::span<const unsigned char> bytes, const Link& link, unsigned type, unsigned direction,
             unsigned edge);
std::int64_t packetSecond(std::span<const unsigned char> metadata, std::int64_t now);
bool remoteAddress(std::uint32_t ip);
} // namespace hotspot_detail
class HotspotCapture {
    struct State;
    std::unique_ptr<State> state;

public:
    explicit HotspotCapture(const _GUID& adapter);
    ~HotspotCapture();
    HotspotSeconds drain(unsigned long& error);
    void stop();
};
} // namespace quota
