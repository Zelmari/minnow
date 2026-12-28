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

// Another program that reads what Minnow has copied. The connection keeps it, so
// that it gets everything even if the clipboard goes.
struct Clipboard::Paste {
    std::vector<std::unique_ptr<Paste>> &all; // where it is kept
    Fd fd;
    Content content;
    std::size_t sent = 0;
    Loop::Clock::time_point moved = Loop::Clock::now();
    Loop::Watch watch{};
    void write();
};

} // namespace minnow::wayland
