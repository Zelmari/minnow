#pragma once

#include "wayland/protocols.hpp"

#include <cstdint>

namespace minnow::wayland {

// A buffer of one pixel with a premultiplied ARGB color, to be stretched over a
// window. Null if there is no memory for it.
Owned<wl_buffer> solid_buffer(Connection &connection, std::uint32_t color);

// A buffer with a copy of these pixels, for cursors.
Owned<wl_buffer> picture_buffer(Connection &connection, Size size, const std::uint32_t *pixels);

} // namespace minnow::wayland
