#include "image/pixels.hpp"

#include "base/limits.hpp"

#include <algorithm>
#include <array>
#include <cerrno>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#include <span>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>
#include <vector>

namespace minnow::image {
namespace {

// From this size on, a mapping wastes less than a copy costs.
constexpr std::size_t map_from = std::size_t{16} << 10;

} // namespace

Pixels::~Pixels() {
    if (mapped_) {
        munmap(data_, bytes());
    } else {
        std::free(data_);
    }
}

bool size_allowed(std::int64_t width, std::int64_t height) noexcept {
    constexpr auto side = static_cast<std::int64_t>(limits::image_side);
    return width > 0 && height > 0 && width <= side && height <= side &&
           static_cast<std::size_t>(width * height) * sizeof(std::uint32_t) <= limits::image_bytes;
}

Result<Pixels> Pixels::create(int width, int height) {
    if (width <= 0 || height <= 0) {
        return failure("The picture is empty");
    }
    auto *data = static_cast<std::uint32_t *>(std::calloc(
        static_cast<std::size_t>(width) * static_cast<std::size_t>(height), sizeof(std::uint32_t)));
    if (data == nullptr) {
        return failure("Not enough memory for the picture", ENOMEM);
    }
    return Pixels(data, width, height, false);
}

Result<Pixels> Pixels::from_memory_file(int fd, int width, int height) {
    if (!size_allowed(width, height)) {
        return failure("The picture is too large");
    }
    const auto bytes =
        static_cast<std::size_t>(width) * static_cast<std::size_t>(height) * sizeof(std::uint32_t);
    // Without these, its owner could cut the file short and crash whoever reads it.
    constexpr int needed = F_SEAL_SHRINK | F_SEAL_WRITE;
    const int seals = fcntl(fd, F_GET_SEALS);
    struct stat info;
    if (seals < 0 || (seals & needed) != needed || fstat(fd, &info) != 0 ||
        static_cast<std::size_t>(info.st_size) != bytes) {
        return failure("The picture's memory is not what it should be");
    }
    if (bytes >= map_from) {
        void *data = mmap(nullptr, bytes, PROT_READ, MAP_PRIVATE, fd, 0);
        if (data == MAP_FAILED) {
            return system_failure("Could not map a picture", errno);
        }
        return Pixels(static_cast<std::uint32_t *>(data), width, height, true);
    }
    auto pixels = create(width, height);
    if (pixels && pread(fd, pixels->data_, bytes, 0) != static_cast<ssize_t>(bytes)) {
        return system_failure("Could not read a picture", errno);
    }
    return pixels;
}

namespace {

// Which source pixels make up one pixel of the result, and how much of each.
struct Weights {
    static constexpr int one = 1 << 14;
    int count = 0; // for each pixel of the result
    std::vector<int> first;
    std::vector<int> values;
};

// Catmull-Rom. Sharper than averaging, and it keeps flat areas flat.
double curve(double x) {
    x = std::abs(x);
    if (x < 1) {
        return (1.5 * x - 2.5) * x * x + 1;
    }
    return x < 2 ? ((-0.5 * x + 2.5) * x - 4) * x + 2 : 0;
}

// Result pixels 0 to `size` show the source from `start`, `length` source pixels long.
Weights weigh(int source_size, double start, double length, int size) {
    const double scale = length / size;
    const double stretch = std::max(scale, 1.0);
    const double reach = 2 * stretch;
    Weights result;
    result.count = std::min(static_cast<int>(std::ceil(reach)) * 2 + 1, source_size);
    result.first.resize(static_cast<std::size_t>(size));
    result.values.resize(static_cast<std::size_t>(size) * static_cast<std::size_t>(result.count));
    std::vector<double> exact(static_cast<std::size_t>(result.count));
    for (int i = 0; i < size; ++i) {
        const double center = std::clamp(start + (i + 0.5) * scale, 0.0, source_size * 1.0);
        const int first =
            std::clamp(static_cast<int>(std::floor(center - reach)), 0, source_size - result.count);
        double sum = 0;
        for (int j = 0; j < result.count; ++j) {
            sum += exact[static_cast<std::size_t>(j)] = curve((first + j + 0.5 - center) / stretch);
        }
        // Rounded so that they still add up to one.
        auto *values =
            &result.values[static_cast<std::size_t>(i) * static_cast<std::size_t>(result.count)];
        double running = 0;
        int given = 0;
        for (int j = 0; j < result.count; ++j) {
            running += exact[static_cast<std::size_t>(j)] / sum * Weights::one;
            values[j] = static_cast<int>(std::lround(running)) - given;
            given += values[j];
        }
        result.first[static_cast<std::size_t>(i)] = first;
    }
    return result;
}

// From the sum of each channel, with the weights in it.
std::uint32_t join(const int *sum) {
    constexpr int half = Weights::one / 2;
    const int alpha = std::clamp((sum[3] + half) / Weights::one, 0, 255);
    const auto color = [&](int value) {
        return static_cast<std::uint32_t>(std::clamp((value + half) / Weights::one, 0, alpha));
    };
    return static_cast<std::uint32_t>(alpha) << 24 | color(sum[2]) << 16 | color(sum[1]) << 8 |
           color(sum[0]);
}

// Pixels that lie next to each other.
std::uint32_t mix(const std::uint32_t *source, const int *weights, int count) {
    std::array<int, 4> sum{};
    for (int i = 0; i < count; ++i) {
        const std::uint32_t pixel = source[i];
        const int weight = weights[i];
        sum[0] += static_cast<int>(pixel & 0xff) * weight;
        sum[1] += static_cast<int>(pixel >> 8 & 0xff) * weight;
        sum[2] += static_cast<int>(pixel >> 16 & 0xff) * weight;
        sum[3] += static_cast<int>(pixel >> 24) * weight;
    }
    return join(sum.data());
}

// The same for whole rows, which the compiler turns into work on many at once.
void add_row(const std::uint32_t *row, std::span<int> sums, int weight) {
    const auto *values = reinterpret_cast<const std::uint8_t *>(row);
    const auto times = static_cast<std::int16_t>(weight);
    for (std::size_t i = 0; i < sums.size(); ++i) {
        sums[i] += static_cast<std::int16_t>(values[i]) * times;
    }
}

struct Part {
    double x, y, width, height;
};

// Draws a part of the source into a box of the result, one direction at a time.
// It keeps only as many rows as one row of the result needs.
void resize(const Rows &source, int source_width, int source_height, const Part &part,
            Pixels &result, int x, int y, int width, int height) {
    const Weights across = weigh(source_width, part.x, part.width, width);
    const Weights down = weigh(source_height, part.y, part.height, height);
    const auto wide = static_cast<std::size_t>(width);
    const auto kept = static_cast<std::size_t>(down.count);
    std::vector<std::uint32_t> rows(wide * kept);
    std::vector<int> sums(wide * 4);
    int next = down.first.front();
    for (std::size_t line = 0; line < static_cast<std::size_t>(height); ++line) {
        const int first = down.first[line];
        for (next = std::max(next, first); next < first + down.count; ++next) {
            const auto *from = source(next);
            auto *to = &rows[static_cast<std::size_t>(next) % kept * wide];
            const int *weights = across.values.data();
            for (std::size_t column = 0; column < wide; ++column, weights += across.count) {
                to[column] = mix(from + across.first[column], weights, across.count);
            }
        }
        std::ranges::fill(sums, 0);
        for (std::size_t i = 0; i < kept; ++i) {
            add_row(&rows[(static_cast<std::size_t>(first) + i) % kept * wide], sums,
                    down.values[line * kept + i]);
        }
        auto *to = result.data() + (y + static_cast<std::ptrdiff_t>(line)) * result.width() + x;
        for (std::size_t column = 0; column < wide; ++column) {
            to[column] = join(&sums[column * 4]);
        }
    }
}

} // namespace

Result<Pixels> fit(const Rows &source, int source_width, int source_height, int natural_width,
                   int natural_height, const Target &target) {
    const auto place = image::place(natural_width, natural_height, false, target);
    // The box in the result that the picture covers, and the part of the source in it.
    const int left = static_cast<int>(std::max(place.x, 0.0));
    const int top = static_cast<int>(std::max(place.y, 0.0));
    const int width =
        std::min(place.width - left, static_cast<int>(std::ceil(place.picture_width)));
    const int height =
        std::min(place.height - top, static_cast<int>(std::ceil(place.picture_height)));
    const double across = source_width / place.picture_width;
    const double down = source_height / place.picture_height;
    const Part part{.x = (left - place.x) * across,
                    .y = (top - place.y) * down,
                    .width = width * across,
                    .height = height * down};
    auto result = Pixels::create(place.width, place.height);
    if (!result) {
        return result;
    }
    if (across == 1 && down == 1) {
        for (int row = 0; row < height; ++row) {
            std::memcpy(result->data() + std::ptrdiff_t{top + row} * result->width() + left,
                        source(static_cast<int>(part.y) + row) +
                            static_cast<std::ptrdiff_t>(part.x),
                        static_cast<std::size_t>(width) * sizeof(std::uint32_t));
        }
        return result;
    }
    resize(source, source_width, source_height, part, *result, left, top, width, height);
    return result;
}

Result<Pixels> fit(Pixels source, int natural_width, int natural_height, const Target &target) {
    const auto place = image::place(natural_width, natural_height, false, target);
    if (source.width() == place.width && source.height() == place.height &&
        source.width() == place.picture_width && source.height() == place.picture_height) {
        return source;
    }
    return fit([&source](int y) { return source.data() + std::ptrdiff_t{y} * source.width(); },
               source.width(), source.height(), natural_width, natural_height, target);
}

} // namespace minnow::image
