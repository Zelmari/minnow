#pragma once

#include "image/protocol.hpp"

#include <cstdint>
#include <string>

namespace minnow::image {

// What the kernel remembers about a file.
struct Known {
    enum class State : std::uint8_t { file, nothing, unsure };
    State state = State::unsure;
    // Only for a file.
    wire::Stamp stamp = {};
    // The number of its mount, as in /proc/self/mountinfo.
    std::uint32_t mount = 0;
};

// Never asks a disk or a network drive, which could take forever, and rather is unsure.
Known look_up(const std::string &path);

} // namespace minnow::image
