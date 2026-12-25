#pragma once

#include "wayland/internal.hpp"

namespace minnow::wayland {

// Collects what the compositor says about a monitor, and publishes it when it
// is complete.
struct Connection::Internal::Output {
    Output(Internal &internal, std::uint32_t global, wl_output *output);

    // Asks for the logical position and size, once the compositor offers them.
    void describe();
    void publish();
    // The monitor is gone.
    void remove();

    struct Events;
    Internal &internal;
    std::uint32_t global;
    Owned<wl_output> output;
    Owned<zxdg_output_v1> details;
    Monitor pending;
    std::string make, model;
    Size mode;
    int transform = 0;
    int whole_scale = 1;
    bool described = false;
    // The connection owns it. Null until it is complete.
    Monitor *published = nullptr;
};

} // namespace minnow::wayland
