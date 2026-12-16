// A virtual GBA Wireless Adapter for every console in a linked session.
//
// Each console gets its own adapter, plugged into its link port. The adapters
// "talk over the air" through a shared hub that lives in the same process: a
// host opens a room, the others see it in their game's list and join, and
// whatever one console sends reaches the others the next time they ask.
// Every device runs all the consoles in the same order, so every device
// computes exactly the same thing; nothing about the adapters goes over the
// network beyond the players' buttons.
//
// Written from the public description of the adapter's protocol
// (gba-link-connection's docs/wireless_adapter.md) and from how Pokemon's
// wireless library drives it.
#pragma once

#include <array>
#include <cstdint>
#include <deque>
#include <memory>
#include <vector>

struct GBA;

namespace pl {

class WirelessHub {
public:
    WirelessHub();
    ~WirelessHub();
    WirelessHub(const WirelessHub&) = delete;
    WirelessHub& operator=(const WirelessHub&) = delete;

    // Plugs an adapter into this console's link port (normal 32-bit mode).
    void attach(GBA* gba);
    // Unplugs every adapter.
    void detachAll();

    struct Adapter;

    // For tests and logs: how many adapters are hosting / connected.
    int hosts() const;
    int clients() const;

private:
    friend struct Adapter;
    std::vector<std::unique_ptr<Adapter>> adapters_;
    uint16_t nextId_ = 0;
    uint16_t newId();
};

}  // namespace pl
