#include "image/raw.hpp"

#include <algorithm>
#include <array>
#include <span>

namespace minnow::image {
namespace {

constexpr int most_samples = 2;
using Samples = std::array<int, most_samples>;

// Where to look in the source for one pixel of the result. Returns how many places.
std::size_t samples(int index, int size, int source, Samples &places) {
    const int begin = static_cast<int>(std::int64_t{index} * source / size);
    const int length = static_cast<int>((std::int64_t{index} + 1) * source / size) - begin;
    const int count = std::min(length, most_samples);
    for (int i = 0; i < count; ++i) {
        places[static_cast<std::size_t>(i)] = begin + (2 * i + 1) * length / (2 * count);
    }
    return static_cast<std::size_t>(count);
}

// Converts a picture that is much larger than it will be shown to about twice
// that size in the same go, which leaves enough detail to shrink the rest well.
// Each square is the average of up to four of its pixels. So the work and the
// memory depend on the size shown, and no program can hold up the shell by
// sending a huge picture. `read` returns the premultiplied pixel at x and y.
template <typename Read>
Result<Pixels> convert(int width, int height, const Target &target, const Read &read) {
    const auto shown = place(width, height, false, target);
    const double shrink = std::min(width / shown.picture_width, height / shown.picture_height);
    const int square = std::max(static_cast<int>(shrink / 2), 1);
    auto pixels = Pixels::create(std::max(width / square, 1), std::max(height / square, 1));
    if (!pixels) {
        return pixels;
    }
    auto *to = pixels->data();
    for (int row = 0; row < pixels->height(); ++row) {
        Samples down;
        const auto rows = samples(row, pixels->height(), height, down);
        for (int column = 0; column < pixels->width(); ++column) {
            if (square == 1) {
                *to++ = read(column, row);
                continue;
            }
            Samples across;
            const auto columns = samples(column, pixels->width(), width, across);
            std::array<std::uint32_t, 4> sum{};
            for (const int y : std::span(down).first(rows)) {
                for (const int x : std::span(across).first(columns)) {
                    const std::uint32_t pixel = read(x, y);
                    for (unsigned i = 0; i < 4; ++i) {
                        sum[i] += pixel >> (8 * i) & 0xff;
                    }
                }
            }
            const auto count = static_cast<std::uint32_t>(rows * columns);
            std::uint32_t pixel = 0;
            for (unsigned i = 0; i < 4; ++i) {
                pixel |= (sum[i] + count / 2) / count << (8 * i);
            }
            *to++ = pixel;
        }
    }
    return fit(std::move(*pixels), width, height, target);
}

} // namespace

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
    return convert(width, height, target, [&](int x, int y) {
        const auto *from = raw.data.data() + y * stride + x * pixel_bytes;
        return raw.format == RawImage::Format::argb
                   ? premultiply(from[1], from[2], from[3], from[0])
                   : premultiply(from[0], from[1], from[2],
                                 raw.format == RawImage::Format::rgba ? from[3] : 255);
    });
}

Result<Pixels> from_memory(const minnow::Pixels &source, const Target &target) {
    if (!size_allowed(source.width, source.height)) {
        return failure("The picture is empty or too large");
    }
    if (source.data.size() !=
        static_cast<std::size_t>(source.width) * static_cast<std::size_t>(source.height)) {
        return failure("The picture has less data than its size needs");
    }
    return convert(source.width, source.height, target, [&source](int x, int y) {
        return source.data[static_cast<std::size_t>(y) * static_cast<std::size_t>(source.width) +
                           static_cast<std::size_t>(x)];
    });
}

} // namespace minnow::image
