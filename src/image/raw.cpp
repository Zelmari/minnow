#include "image/raw.hpp"

#include <algorithm>
#include <cstdint>

namespace minnow::image {
namespace {

// A row or column of the converted picture stands for a range of the source. At
// most this many places in it count, in runs that lie side by side: a run holds
// every phase of a fine pattern, so stripes and checkerboards become an even
// grey, where single places could all fall on the dark ones.
constexpr int most_samples = 16;
constexpr int run = 8;

struct Range {
    int begin, length;

    static Range of(int index, int size, int source) {
        const auto edge = [&](int i) { return static_cast<int>(std::int64_t{i} * source / size); };
        return {.begin = edge(index), .length = edge(index + 1) - edge(index)};
    }
    int samples() const { return std::min(length, most_samples); }
    // Calls it with the start and the length of each run.
    template <typename Visit> void visit(const Visit &visit) const {
        if (length <= most_samples) {
            visit(begin, length);
            return;
        }
        constexpr int runs = most_samples / run;
        for (int i = 0; i < runs; ++i) {
            visit(begin + (2 * i + 1) * length / (2 * runs) - run / 2, run);
        }
    }
};

// One pixel of the source. The colors only become premultiplied with the weight,
// which is much faster for a sum than doing it for each.
struct Sample {
    std::uint64_t red_blue, alpha_green; // each a pair of 32 bits
    std::uint32_t weight;

    static Sample of(std::uint32_t red, std::uint32_t green, std::uint32_t blue,
                     std::uint32_t alpha) {
        return {std::uint64_t{red} << 32 | blue, std::uint64_t{255} << 32 | green, alpha};
    }
    static Sample premultiplied(std::uint32_t pixel) {
        return {std::uint64_t{pixel >> 16 & 0xff} << 32 | (pixel & 0xff),
                std::uint64_t{pixel >> 24} << 32 | (pixel >> 8 & 0xff), 255};
    }
    std::uint32_t pixel() const {
        const auto part = [this](std::uint64_t value) {
            return (static_cast<std::uint32_t>(value) * weight + 127) / 255;
        };
        return part(alpha_green >> 32) << 24 | part(red_blue >> 32) << 16 | part(alpha_green) << 8 |
               part(red_blue);
    }
};

// Converts a picture that is much larger than it will be shown to about twice
// that size in the same go, which leaves enough detail to shrink the rest well.
// Each pixel is the average of a square, or of parts of it if it is large. So
// the work and the memory depend on the size shown, and no program can hold up
// the shell by sending a huge picture. `read` returns the sample at x and y.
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
        const auto down = Range::of(row, pixels->height(), height);
        for (int column = 0; column < pixels->width(); ++column) {
            if (square == 1) {
                *to++ = read(column, row).pixel();
                continue;
            }
            const auto across = Range::of(column, pixels->width(), width);
            // Two channels in each, with room for the sum of all samples.
            std::uint64_t red_blue = 0;
            std::uint64_t alpha_green = 0;
            down.visit([&](int top, int rows) {
                for (int y = top; y < top + rows; ++y) {
                    across.visit([&](int left, int columns) {
                        for (int x = left; x < left + columns; ++x) {
                            const Sample sample = read(x, y);
                            red_blue += sample.red_blue * sample.weight;
                            alpha_green += sample.alpha_green * sample.weight;
                        }
                    });
                }
            });
            const auto total = static_cast<std::uint32_t>(down.samples() * across.samples()) * 255;
            const auto mean = [total](std::uint64_t sum) {
                return (static_cast<std::uint32_t>(sum) + total / 2) / total;
            };
            *to++ = mean(alpha_green >> 32) << 24 | mean(red_blue >> 32) << 16 |
                    mean(alpha_green) << 8 | mean(red_blue);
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
                   ? Sample::of(from[1], from[2], from[3], from[0])
                   : Sample::of(from[0], from[1], from[2],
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
        return Sample::premultiplied(
            source.data[static_cast<std::size_t>(y) * static_cast<std::size_t>(source.width) +
                        static_cast<std::size_t>(x)]);
    });
}

} // namespace minnow::image
