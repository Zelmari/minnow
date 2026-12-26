#include "image/raw.hpp"

#include <algorithm>

namespace minnow::image {

Result<Pixels> from_raw(const RawImage &raw, const Target &target) {
    if (!size_allowed(raw.width, raw.height)) {
        return failure("The picture is empty or too large");
    }
    const std::int64_t pixel_bytes = raw.format == RawImage::Format::rgb ? 3 : 4;
    const std::int64_t row_bytes = raw.width * pixel_bytes;
    const std::int64_t stride = raw.stride == 0 ? row_bytes : raw.stride;
    const auto available = static_cast<std::int64_t>(raw.data.size());
    // The last row may end early, as GTK leaves out its padding.
    if (stride < row_bytes || stride > available ||
        (raw.height - 1) * stride + row_bytes > available) {
        return failure("The picture has less data than its size needs");
    }
    const int width = static_cast<int>(raw.width);
    const int height = static_cast<int>(raw.height);
    auto pixels = Pixels::create(width, height);
    if (!pixels) {
        return pixels;
    }
    for (int row = 0; row < height; ++row) {
        const auto *from = raw.data.data() + row * stride;
        auto *to = pixels->data() + std::ptrdiff_t{row} * width;
        for (int column = 0; column < width; ++column, from += pixel_bytes) {
            to[column] = raw.format == RawImage::Format::argb
                             ? premultiply(from[1], from[2], from[3], from[0])
                             : premultiply(from[0], from[1], from[2],
                                           raw.format == RawImage::Format::rgba ? from[3] : 255);
        }
    }
    return fit(std::move(*pixels), width, height, target);
}

Result<Pixels> from_memory(const minnow::Pixels &source, const Target &target) {
    if (!size_allowed(source.width, source.height)) {
        return failure("The picture is empty or too large");
    }
    auto pixels = Pixels::create(source.width, source.height);
    if (!pixels) {
        return pixels;
    }
    if (source.data.size() != pixels->size()) {
        return failure("The picture has less data than its size needs");
    }
    std::ranges::copy(source.data, pixels->data());
    return fit(std::move(*pixels), source.width, source.height, target);
}

} // namespace minnow::image
