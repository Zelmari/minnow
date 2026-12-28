#pragma once

#include "wayland/protocols.hpp"

#include <cstdint>
#include <memory>

namespace minnow::wayland {

// A buffer of one pixel with a premultiplied ARGB color, to be stretched over a
// window. Null if there is no memory for it.
Owned<wl_buffer> solid_buffer(Connection &connection, std::uint32_t color);

// A buffer with a copy of these pixels, for cursors.
Owned<wl_buffer> picture_buffer(Connection &connection, Size size, const std::uint32_t *pixels);

// A buffer that the compositor fills and we read.
class ReadableBuffer {
  public:
    // The format is one with 32 bits for each pixel.
    static Result<std::unique_ptr<ReadableBuffer>> create(Connection &connection, Size size,
                                                          std::uint32_t format);
    virtual ~ReadableBuffer() = default;
    virtual wl_buffer *object() const noexcept = 0;
    // Row by row, without gaps.
    virtual const std::uint32_t *pixels() const noexcept = 0;
};

} // namespace minnow::wayland
