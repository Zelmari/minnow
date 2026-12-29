#include "image/raw.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <utility>
#include <vector>

namespace minnow::image {
namespace {

// Where the channels of one pixel lie, in bytes.
struct Layout {
    std::size_t bytes;
    std::size_t red, green, blue;
    std::size_t alpha; // the same as `bytes` if there is none
    bool premultiplied;
};

struct Source {
    const std::uint8_t *data;
    std::size_t stride;
    int width, height;
    Layout layout;

    const std::uint8_t *row(int y) const { return data + static_cast<std::size_t>(y) * stride; }
    std::uint32_t pixel(int x, int y) const {
        const auto *from = row(y) + static_cast<std::size_t>(x) * layout.bytes;
        const std::uint32_t alpha = layout.alpha < layout.bytes ? from[layout.alpha] : 255;
        const auto color =
            std::array<std::uint32_t, 3>{from[layout.red], from[layout.green], from[layout.blue]};
        return layout.premultiplied ? alpha << 24 | color[0] << 16 | color[1] << 8 | color[2]
                                    : premultiply(color[0], color[1], color[2], alpha);
    }
};

// What a row or column of the result shows of the source.
struct Range {
    double begin, end;

    static Range of(int index, double start, double scale, int source) {
        const double end =
            std::clamp(start + (index + 1) * scale, 1.0, static_cast<double>(source));
        return {.begin = std::clamp(start + index * scale, 0.0, end - 1), .end = end};
    }
    int first() const { return static_cast<int>(begin); }
    int last() const { return static_cast<int>(std::ceil(end)) - 1; }
    // How much of a row or column lies in it.
    double share(int index) const {
        return std::min(end, index + 1.0) - std::max(begin, static_cast<double>(index));
    }
};

// Of a large range, only this many rows count, in two runs that lie side by side
// in themselves. Together they hold every phase of patterns that repeat after 2,
// 4, 8 or 16 rows, so stripes and checkerboards become an even grey, where evenly
// spaced rows could all be dark ones.
constexpr int most_rows = 16;
constexpr int run = most_rows / 2;
// How much a whole row counts. The sums of all rows still fit into 16 bits.
constexpr int whole = 16;
static_assert(most_rows * whole * 255 <= 65535);

// Calls it with each row that counts and how much it does. Returns the sum of that.
template <typename Visit> int visit_rows(const Range &range, const Visit &visit) {
    const double length = range.end - range.begin;
    int total = 0;
    if (length <= most_rows) {
        for (int row = range.first(); row <= range.last(); ++row) {
            // Rounding must not add up to more than there is room for.
            const int weight = std::min(static_cast<int>(std::lround(range.share(row) * whole)),
                                        most_rows * whole - total);
            if (weight > 0) {
                visit(row, weight);
                total += weight;
            }
        }
        return total;
    }
    // About half of the range, and half of a pattern more than a whole number of them.
    const int apart = (static_cast<int>(length) / 2 - run) / most_rows * most_rows + run;
    const int first = range.first() + (static_cast<int>(length) - apart - run) / 2;
    for (int i = 0; i < run; ++i) {
        visit(first + i, whole);
        visit(first + apart + i, whole);
    }
    return most_rows * whole;
}

void add_plain(const std::uint8_t *row, std::uint16_t *sums, std::size_t count, int weight) {
    const auto times = static_cast<std::uint16_t>(weight);
    for (std::size_t i = 0; i < count; ++i) {
        sums[i] = static_cast<std::uint16_t>(sums[i] + row[i] * times);
    }
}

// Two pixels of four bytes at a time. The colors get premultiplied on the way.
template <int Alpha>
void add_with_alpha(const std::uint8_t *row, std::uint16_t *sums, std::size_t count, int weight) {
    typedef std::uint8_t Bytes __attribute__((vector_size(8)));
    typedef std::uint16_t Halves __attribute__((vector_size(16)));
    Halves opaque{};
    const Halves times = Halves{} + static_cast<std::uint16_t>(weight);
    opaque[Alpha] = opaque[Alpha + 4] = 255;
    const auto add = [&](const std::uint8_t *from, std::uint16_t *to, std::size_t size) {
        Bytes bytes{};
        Halves sum{};
        std::memcpy(&bytes, from, size);
        std::memcpy(&sum, to, size * 2);
        const auto pixels = __builtin_convertvector(bytes, Halves);
        const Halves alpha = __builtin_shufflevector(pixels, pixels, Alpha, Alpha, Alpha, Alpha,
                                                     Alpha + 4, Alpha + 4, Alpha + 4, Alpha + 4);
        // Divides by 255, rounded.
        const Halves product = (pixels | opaque) * alpha + 128;
        sum += ((product + (product >> 8)) >> 8) * times;
        std::memcpy(to, &sum, size * 2);
    };
    std::size_t i = 0;
    for (; i + 8 <= count; i += 8) {
        add(row + i, sums + i, 8);
    }
    if (i < count) {
        add(row + i, sums + i, 4);
    }
}

void add_row(const Layout &layout, const std::uint8_t *row, std::uint16_t *sums, std::size_t count,
             int weight) {
    if (layout.premultiplied || layout.alpha == layout.bytes) {
        add_plain(row, sums, count, weight);
    } else if (layout.alpha == 0) {
        add_with_alpha<0>(row, sums, count, weight);
    } else {
        add_with_alpha<3>(row, sums, count, weight);
    }
}

// Pixels next to each other that make up one of the result.
struct Columns {
    int first, count;
    // How much of the first and the last one does not belong to it.
    float before, after;
    float size;
};

// `sums` starts with the first of them.
template <std::size_t Channels>
std::uint32_t average(const Layout &layout, const std::uint16_t *sums, const Columns &columns,
                      float weight) {
    std::array<std::uint32_t, 4> total{};
    const auto *last = sums + static_cast<std::size_t>(columns.count - 1) * Channels;
    for (const auto *from = sums; from <= last; from += Channels) {
        for (std::size_t channel = 0; channel < Channels; ++channel) {
            total[channel] += from[channel];
        }
    }
    // Much faster than to divide whole numbers, and precise enough.
    const float share = 1 / (columns.size * weight);
    std::array<std::uint32_t, 4> mean{};
    for (std::size_t channel = 0; channel < Channels; ++channel) {
        const float sum = static_cast<float>(static_cast<std::int32_t>(total[channel])) -
                          static_cast<float>(sums[channel]) * columns.before -
                          static_cast<float>(last[channel]) * columns.after;
        mean[channel] = static_cast<std::uint32_t>(static_cast<std::int32_t>(sum * share + 0.5F));
    }
    return (layout.alpha < Channels ? mean[layout.alpha] : 255) << 24 | mean[layout.red] << 16 |
           mean[layout.green] << 8 | mean[layout.blue];
}

// Each pixel of the result is the average of what it covers. The shell does this
// itself, so it has to be fast: rows are added up first, which the compiler turns
// into work on many pixels at once.
Result<Pixels> shrink(const Source &source, const Placement &place) {
    auto result = Pixels::create(place.width, place.height);
    if (!result) {
        return result;
    }
    const double across = source.width / place.picture_width;
    const double down = source.height / place.picture_height;
    // The box in the result that the picture covers.
    const int left = static_cast<int>(std::max(place.x, 0.0));
    const int top = static_cast<int>(std::max(place.y, 0.0));
    const int width =
        std::min(place.width - left, static_cast<int>(std::ceil(place.picture_width)));
    const int height =
        std::min(place.height - top, static_cast<int>(std::ceil(place.picture_height)));
    std::vector<Columns> columns;
    columns.reserve(static_cast<std::size_t>(width));
    for (int i = 0; i < width; ++i) {
        const auto range = Range::of(i, (left - place.x) * across, across, source.width);
        columns.push_back({.first = range.first(),
                           .count = range.last() - range.first() + 1,
                           .before = static_cast<float>(range.begin - range.first()),
                           .after = static_cast<float>(range.last() + 1 - range.end),
                           .size = static_cast<float>(range.end - range.begin)});
    }
    const auto channels = source.layout.bytes;
    const auto first = static_cast<std::size_t>(columns.front().first) * channels;
    const auto end =
        static_cast<std::size_t>(columns.back().first + columns.back().count) * channels;
    std::vector<std::uint16_t> sums(end - first);
    for (int y = 0; y < height; ++y) {
        const auto range = Range::of(y, (top - place.y) * down, down, source.height);
        std::ranges::fill(sums, 0);
        const auto weight = static_cast<float>(visit_rows(range, [&](int row, int weight) {
            add_row(source.layout, source.row(row) + first, sums.data(), sums.size(), weight);
        }));
        auto *to = result->data() + std::ptrdiff_t{top + y} * result->width() + left;
        for (const auto &column : columns) {
            const auto *from =
                sums.data() + static_cast<std::size_t>(column.first) * channels - first;
            *to++ = channels == 4 ? average<4>(source.layout, from, column, weight)
                                  : average<3>(source.layout, from, column, weight);
        }
    }
    return result;
}

Result<Pixels> convert(const Source &source, const Target &target) {
    const auto shown = place(source.width, source.height, false, target);
    // Below this, single pixels matter, and averages would look uneven.
    constexpr double much = 4;
    if (source.width >= much * shown.picture_width &&
        source.height >= much * shown.picture_height) {
        return shrink(source, shown);
    }
    std::vector<std::uint32_t> line(static_cast<std::size_t>(source.width));
    const auto row = [&](int y) {
        for (int x = 0; x < source.width; ++x) {
            line[static_cast<std::size_t>(x)] = source.pixel(x, y);
        }
        return std::as_const(line).data();
    };
    return fit(row, source.width, source.height, source.width, source.height, target);
}

Layout layout_of(RawImage::Format format) {
    switch (format) {
    case RawImage::Format::argb:
        return {.bytes = 4, .red = 1, .green = 2, .blue = 3, .alpha = 0, .premultiplied = false};
    case RawImage::Format::rgb:
        return {.bytes = 3, .red = 0, .green = 1, .blue = 2, .alpha = 3, .premultiplied = false};
    case RawImage::Format::rgba:
        break;
    }
    return {.bytes = 4, .red = 0, .green = 1, .blue = 2, .alpha = 3, .premultiplied = false};
}

} // namespace

Result<Pixels> from_raw(const RawImage &raw, const Target &target) {
    if (!size_allowed(raw.width, raw.height)) {
        return failure("The picture is empty or too large");
    }
    const auto layout = layout_of(raw.format);
    const std::int64_t row_bytes = raw.width * static_cast<std::int64_t>(layout.bytes);
    const std::int64_t stride = raw.stride == 0 ? row_bytes : raw.stride;
    const auto available = static_cast<std::int64_t>(raw.data.size());
    // The last row may end early, as GTK leaves out its padding.
    if (stride < row_bytes || stride > available ||
        (raw.height - 1) * stride + row_bytes > available) {
        return failure("The picture has less data than its size needs");
    }
    return convert({.data = raw.data.data(),
                    .stride = static_cast<std::size_t>(stride),
                    .width = static_cast<int>(raw.width),
                    .height = static_cast<int>(raw.height),
                    .layout = layout},
                   target);
}

Result<Pixels> from_memory(const minnow::Pixels &source, const Target &target) {
    if (!size_allowed(source.width, source.height)) {
        return failure("The picture is empty or too large");
    }
    if (source.data.size() !=
        static_cast<std::size_t>(source.width) * static_cast<std::size_t>(source.height)) {
        return failure("The picture has less data than its size needs");
    }
    return from_pixels(source.data.data(), source.width, source.height, Order::argb, target);
}

Result<Pixels> from_pixels(const std::uint32_t *pixels, int width, int height, Order order,
                           const Target &target) {
    if (!size_allowed(width, height)) {
        return failure("The picture is empty or too large");
    }
    // The lowest byte comes first.
    const bool swapped = order == Order::abgr || order == Order::xbgr;
    const bool opaque = order == Order::xrgb || order == Order::xbgr;
    return convert({.data = reinterpret_cast<const std::uint8_t *>(pixels),
                    .stride = static_cast<std::size_t>(width) * sizeof(std::uint32_t),
                    .width = width,
                    .height = height,
                    .layout = {.bytes = 4,
                               .red = swapped ? 0U : 2U,
                               .green = 1,
                               .blue = swapped ? 2U : 0U,
                               .alpha = opaque ? 4U : 3U,
                               .premultiplied = true}},
                   target);
}

} // namespace minnow::image
