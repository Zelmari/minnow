#pragma once

#include "wayland/clipboard.hpp"
#include "wayland/protocols.hpp"

#include <memory>
#include <string>
#include <vector>

namespace minnow::wayland {

// Tells what is on the clipboard. The connection keeps it until the compositor
// says that it has finished: an offer that arrives for a destroyed device is
// lost, together with the ID that the compositor chose for it, and one of the
// next offers then ends the connection. Between two users it only follows what
// is offered, and reads nothing.
struct Clipboard::Device {
    std::vector<std::unique_ptr<Device>> *all = nullptr; // where it is kept
    Owned<ext_data_control_device_v1> object;
    std::uint32_t seat = 0;
    Clipboard *user = nullptr;
    // The compositor has said what there is.
    bool known = false;
    // An offer is introduced first, and then becomes the clipboard.
    Owned<ext_data_control_offer_v1> introduced, offer;
    std::vector<std::string> introduced_types, types;
};

} // namespace minnow::wayland
