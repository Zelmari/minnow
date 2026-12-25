#pragma once

#include "base/error.hpp"
#include "wayland/geometry.hpp"
#include "wayland/input.hpp"

#include <cstdint>
#include <optional>
#include <span>
#include <string_view>
#include <vector>

// Cursors from the user's XCursor theme, for compositors that cannot draw them
// by name. Animated cursors show their first picture.
namespace minnow::wayland {

struct CursorImage {
    Size size;
    int hot_x = 0, hot_y = 0;
    std::vector<std::uint32_t> pixels; // premultiplied ARGB
};

// The picture in an XCursor file that is closest to a size.
std::optional<CursorImage> read_cursor(std::span<const std::uint8_t> file, int size);

// Looks in $XCURSOR_THEME and the themes it is based on, along $XCURSOR_PATH.
// The scale multiplies $XCURSOR_SIZE.
std::optional<CursorImage> find_cursor(Cursor cursor, int scale);

} // namespace minnow::wayland
