#pragma once

#include "base/picture.hpp"
#include "image/pixels.hpp"

#include <cstdint>
#include <span>

namespace minnow::image {

// Pixels as other programs send them. Nothing in here is trusted.
struct RawImage {
    enum class Format : std::uint8_t {
        // Tray icons: alpha, red, green, blue, not premultiplied.
        argb,
        // Notifications, without and with alpha.
        rgb,
        rgba,
    };
    std::span<const std::uint8_t> data;
    std::int64_t width = 0, height = 0;
    // Bytes from one row to the next. 0 if there is no gap between them.
    std::int64_t stride = 0;
    Format format = Format::argb;
};

// Checks the sizes against the data, converts and shrinks to the target. The time
// this takes depends on the target and hardly on the size of the source.
Result<Pixels> from_raw(const RawImage &raw, const Target &target);
// The same for pixels that a service has converted already.
Result<Pixels> from_memory(const minnow::Pixels &source, const Target &target);
// The same for premultiplied ARGB without gaps between the rows. opaque: the alpha
// channel means nothing.
Result<Pixels> from_pixels(const std::uint32_t *pixels, int width, int height, bool opaque,
                           const Target &target);

} // namespace minnow::image
