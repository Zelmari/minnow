#pragma once

#include "wayland/geometry.hpp"

#include <string>

struct wl_output;

namespace minnow::wayland {

// One monitor, as the compositor describes it. The connection owns it. It is
// gone after Connection::on_monitor_removed, so remember the name instead of
// the address: the name stays the same after a reload or when the monitor is
// plugged in again.
struct Monitor {
    std::string name{};        // "DP-1"
    std::string description{}; // "Dell Inc. U2720Q 5YNF123"
    // Where it is on the desktop and how large, in logical pixels.
    int x = 0, y = 0;
    Size size{};
    // Real pixels, already swapped if the monitor is turned on its side.
    Size pixels{};
    double scale = 1;
    // 0, 90, 180 or 270 degrees, counted as in the compositor's settings.
    int rotation = 0;
    bool flipped = false;
    double refresh_rate = 0; // Hz, 0 if unknown

    wl_output *output = nullptr;

    bool operator==(const Monitor &) const = default;
};

} // namespace minnow::wayland
