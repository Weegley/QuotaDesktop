#include "metered.h"
#include <windows.h>
#include <wcmapi.h>
#include <iostream>
#include <stdexcept>

namespace {
using namespace quota;

void check(bool passed, const char* message) {
    if (!passed)
        throw std::runtime_error(message);
}

const MeteredState original{"adapter", "network", "profile", WCM_CONNECTION_COST_UNRESTRICTED,
                            WCM_CONNECTION_COST_SOURCE_DEFAULT};
const MeteredState fixed{"adapter", "network", "profile", WCM_CONNECTION_COST_FIXED,
                         WCM_CONNECTION_COST_SOURCE_USER};

struct Fixture {
    MeteredState live = original;
    DWORD readError = 0, writeError = 0;
    int reads = 0, writes = 0;
    metered_detail::Write fallback;
    bool ignoreWrite = false, switchNetwork = false;

    DWORD run(bool enable, const MeteredState& saved = original) {
        return metered_detail::update(
            saved, enable,
            [&](const std::string& adapter, MeteredState& current) {
                check(adapter == saved.adapter, "wrong adapter queried");
                ++reads;
                current = live;
                return readError;
            },
            [&](const MeteredState& target) {
                check(sameMeteredNetwork(live, target), "wrong network changed");
                ++writes;
                if (!writeError && !ignoreWrite)
                    live = target;
                if (switchNetwork)
                    live.network = "other";
                return writeError;
            },
            fallback);
    }
};

void tests() {
    MeteredState blank;
    check(!sameMeteredNetwork(blank, blank) && !isMetered(blank), "unknown state");
    auto invalid = original;
    check(queryMetered("", invalid) == ERROR_INVALID_PARAMETER && invalid == blank, "no default adapter");
    check(queryMetered("{00000000-0000-0000-0000-000000000000}", invalid) == ERROR_INVALID_PARAMETER,
          "no global interface");

    Fixture f;
    check(!f.run(true) && f.live == fixed && f.reads == 2 && f.writes == 1, "enable and verify");
    check(!f.run(true) && f.writes == 1, "do not rewrite metered networks");
    f.live = original;
    check(!f.run(true) && f.writes == 2 && f.live == fixed, "reapply after Windows reset");
    check(!f.run(false) && f.live == original && f.writes == 3, "restore original default");
    check(!f.run(false) && f.writes == 3, "idempotent restore");

    f = {};
    f.live.source = WCM_CONNECTION_COST_SOURCE_USER;
    f.ignoreWrite = true;
    check(f.run(false) == ERROR_RETRY && f.writes == 1, "source not restored");
    f.ignoreWrite = false;
    check(!f.run(false) && f.live == original && f.writes == 2, "restore source without cost change");

    auto variable = fixed;
    variable.cost = WCM_CONNECTION_COST_VARIABLE;
    f = {};
    f.live = variable;
    check(!f.run(true, variable) && !f.run(false, variable) && !f.writes, "preserve variable cost");
    f.live = original;
    check(!f.run(true, variable) && f.live == variable, "reapply original variable cost");
    f.live = fixed;
    check(!f.run(false, variable) && f.live == variable, "restore exact metered cost");
    f.live.cost |= WCM_CONNECTION_COST_ROAMING;
    check(isMetered(f.live) && f.run(false) == ERROR_ACCESS_DENIED && f.writes == 2, "read-only cost flags");

    for (auto member : {&MeteredState::adapter, &MeteredState::network, &MeteredState::profile}) {
        f = {};
        f.live.*member = "other";
        check(f.run(true) == ERROR_NETWORK_UNREACHABLE && f.run(false) == ERROR_NETWORK_UNREACHABLE && !f.writes,
              "do not touch different network");
    }
    for (auto source : {WCM_CONNECTION_COST_SOURCE_GP, WCM_CONNECTION_COST_SOURCE_OPERATOR}) {
        f = {};
        f.live.source = source;
        check(f.run(true) == ERROR_ACCESS_DENIED && !f.writes, "respect managed networks");
    }
    f = {};
    auto bad = original;
    bad.cost = WCM_CONNECTION_COST_UNKNOWN;
    check(f.run(true, bad) == ERROR_ACCESS_DENIED && !f.writes, "reject unknown original cost");
    f.readError = ERROR_NOT_CONNECTED;
    check(f.run(true) == ERROR_NOT_CONNECTED && !f.writes, "disconnected");
    f = {};
    f.writeError = ERROR_ACCESS_DENIED;
    check(f.run(true) == ERROR_ACCESS_DENIED && f.writes == 1 && f.reads == 1, "propagate denied write");
    f = {};
    f.ignoreWrite = true;
    check(f.run(true) == ERROR_RETRY && f.reads == 2, "verify effective cost");
    int fallbacks = 0;
    f.fallback = [&](const MeteredState& target) {
        ++fallbacks;
        f.live = target;
        return ERROR_SUCCESS;
    };
    check(!f.run(true) && f.live == fixed && fallbacks == 1, "WCM accepted but ignored");
    check(!f.run(false) && f.live == original && fallbacks == 2, "fallback restores exact default");
    f.writeError = ERROR_ACCESS_DENIED;
    check(f.run(true) == ERROR_ACCESS_DENIED && fallbacks == 2, "no fallback after denied write");
    f.writeError = 0;
    f.switchNetwork = true;
    check(f.run(true) == ERROR_NETWORK_UNREACHABLE && fallbacks == 2, "no fallback after network change");
    f.live = original;
    f.switchNetwork = false;
    f.fallback = [](const MeteredState&) { return ERROR_TIMEOUT; };
    check(f.run(true) == ERROR_TIMEOUT, "fallback timeout");
    f.fallback = [](const MeteredState&) { return ERROR_SUCCESS; };
    check(f.run(true) == ERROR_RETRY, "verify fallback readback");
    f.fallback = [&](const MeteredState&) {
        f.live.network = "changed";
        return ERROR_SUCCESS;
    };
    check(f.run(true) == ERROR_NETWORK_UNREACHABLE, "verify network after fallback");
    f = {};
    f.writeError = ERROR_INVALID_PARAMETER;
    check(f.run(true) == ERROR_INVALID_PARAMETER && f.reads == 1, "no implicit retry");
    using metered_detail::ethernetCost;
    using Cost = std::pair<DWORD, DWORD>;
    check(ethernetCost(fixed, 0, false) == Cost{2, 0}, "LAN enable from Windows default");
    check(ethernetCost(fixed, 0, true) == Cost{2, 2}, "LAN retry using explicit cost");
    check(ethernetCost(original, 2, false) == Cost{0, 2}, "LAN return to Windows default");
    check(ethernetCost(variable, 0, false) == Cost{4, 0}, "LAN variable cost");
    check(ethernetCost(fixed, 2, false) == Cost{2, 2}, "LAN preserve explicit user setting");
    auto bridge = fixed;
    bridge.profile = "Bridge One";
    using metered_detail::wifiCostArguments;
    check(wifiCostArguments(bridge, L"Wi Fi") ==
              L"wlan set profileparameter name=\"Bridge One\" interface=\"Wi Fi\" cost=fixed",
          "bound arguments");
    check(wifiCostArguments(original, L"WiFi").ends_with(L"cost=default"), "Windows default");
    check(wifiCostArguments(variable, L"WiFi").ends_with(L"cost=variable"), "variable cost");
    check(wifiCostArguments(fixed, L"*").empty() && wifiCostArguments(fixed, L"").empty(), "require interface");
    for (auto name : {"*", "foo\" other", "name\\", "a\nb", "", "Name?"}) {
        bridge.profile = name;
        check(wifiCostArguments(bridge, L"WiFi").empty(), "unsafe WLAN name");
    }
    f = {};
    f.switchNetwork = true;
    check(f.run(true) == ERROR_NETWORK_UNREACHABLE && f.writes == 1, "profile changed on readback");
}
} // namespace

int main(int argc, char** argv) {
    if (argc == 3 && std::string(argv[1]) == "--query") {
        quota::MeteredState current;
        const auto error = quota::queryMetered(argv[2], current);
        std::cout << "Status " << error << ", cost " << current.cost << ", source " << current.source << '\n';
        return error ? 1 : 0;
    }
    tests();
    return 0;
}
