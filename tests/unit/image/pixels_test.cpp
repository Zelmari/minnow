#include "base/fd.hpp"
#include "base/limits.hpp"
#include "image/pixels.hpp"
#include "image/raw.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdlib>
#include <fcntl.h>
#include <gtest/gtest.h>
#include <limits>
#include <span>
#include <sys/mman.h>
#include <unistd.h>
#include <utility>
#include <vector>

namespace minnow::image {
namespace {

Pixels filled(int width, int height, std::uint32_t color) {
    auto pixels = Pixels::create(width, height);
    std::ranges::fill(std::span(pixels->data(), pixels->size()), color);
    return std::move(*pixels);
}

std::uint32_t at(const Pixels &pixels, int x, int y) {
    return pixels.data()[std::ptrdiff_t{y} * pixels.width() + x];
}

TEST(Place, IconsAreSquareAndCentered) {
    const auto wide = place(100, 50, true, {.width = 48, .height = 48, .fit = Fit::icon});
    EXPECT_EQ(wide.width, 48);
    EXPECT_EQ(wide.height, 48);
    EXPECT_EQ(wide.x, 0);
    EXPECT_EQ(wide.y, 12);
    EXPECT_EQ(wide.picture_width, 48);
    EXPECT_EQ(wide.picture_height, 24);
}

TEST(Place, IconsThatNearlyFitStaySharp) {
    const Target target{.width = 24, .height = 24, .fit = Fit::icon};
    EXPECT_EQ(place(22, 22, false, target).picture_width, 22);
    EXPECT_EQ(place(22, 22, false, target).x, 1);
    EXPECT_EQ(place(22, 22, true, target).picture_width, 24);
    EXPECT_EQ(place(16, 16, false, target).picture_width, 24);
}

TEST(Place, ContainKeepsTheShapeAndNeverEnlargesBitmaps) {
    const auto both = place(400, 100, false, {.width = 200, .height = 200});
    EXPECT_EQ(both.width, 200);
    EXPECT_EQ(both.height, 50);
    const auto by_height = place(400, 100, false, {.height = 50});
    EXPECT_EQ(by_height.width, 200);
    const auto small = place(40, 10, false, {.width = 200, .height = 200});
    EXPECT_EQ(small.width, 40);
    const auto drawing = place(40, 10, true, {.width = 200, .height = 200});
    EXPECT_EQ(drawing.width, 200);
    const auto natural = place(40, 10, true, {.scale = 1.5F});
    EXPECT_EQ(natural.width, 60);
    EXPECT_EQ(natural.height, 15);
}

TEST(Place, CoverCutsBothSidesEqually) {
    const auto wide = place(400, 100, false, {.width = 50, .height = 50, .fit = Fit::cover});
    EXPECT_EQ(wide.width, 50);
    EXPECT_EQ(wide.height, 50);
    EXPECT_EQ(wide.picture_width, 200);
    EXPECT_EQ(wide.x, -75);
    // Too small: the same part of the picture, not enlarged.
    const auto small = place(40, 10, false, {.width = 50, .height = 50, .fit = Fit::cover});
    EXPECT_EQ(small.width, 10);
    EXPECT_EQ(small.height, 10);
    EXPECT_EQ(small.picture_width, 40);
}

TEST(Place, StaysWithinTheLimits) {
    const double extremes[] = {1e-300, 0.1, 1, 8192, 1e9, 1e300};
    for (const double width : extremes) {
        for (const double height : extremes) {
            for (const bool vector : {false, true}) {
                for (const auto fit : {Fit::icon, Fit::contain, Fit::cover}) {
                    for (const int side : {0, 1, 8192}) {
                        const auto result =
                            place(width, height, vector,
                                  {.width = side, .height = side, .fit = fit, .scale = 1e30F});
                        EXPECT_TRUE(size_allowed(result.width, result.height))
                            << width << " x " << height << " in " << side << " gives "
                            << result.width << " x " << result.height;
                    }
                }
            }
        }
    }
    EXPECT_EQ(to_pixels(24, 1.5F), 36);
    EXPECT_EQ(to_pixels(24, std::numeric_limits<float>::quiet_NaN()), 24);
    EXPECT_EQ(to_pixels(24, std::numeric_limits<float>::infinity()), 24);
    EXPECT_EQ(to_pixels(-1, 1), 0);
    EXPECT_EQ(to_pixels(std::numeric_limits<int>::max(), 1e30F), 8192);
}

TEST(Pixels, ResizingKeepsFlatColors) {
    for (const std::uint32_t color : {0xffffffffU, 0xff336699U, 0x80402010U, 0x01010101U, 0U}) {
        for (const int from : {1, 2, 3, 17, 64, 500}) {
            for (const int to : {1, 5, 24, 129}) {
                const auto result = fit(filled(from, from, color), from, from,
                                        {.width = to, .height = to, .fit = Fit::icon});
                ASSERT_TRUE(result);
                const int middle = to / 2;
                ASSERT_EQ(at(*result, middle, middle), color) << from << " to " << to;
            }
        }
    }
}

TEST(Pixels, ResizingIsSmoothAndStaysPremultiplied) {
    // A hard edge between a bright and a see-through half.
    auto source = filled(64, 64, 0);
    for (int y = 0; y < 64; ++y) {
        for (int x = 32; x < 64; ++x) {
            source.data()[y * 64 + x] = 0xffffffff;
        }
    }
    const auto result =
        fit(std::move(source), 64, 64, {.width = 27, .height = 27, .fit = Fit::icon});
    ASSERT_TRUE(result);
    EXPECT_EQ(at(*result, 0, 13), 0U);
    EXPECT_EQ(at(*result, 26, 13), 0xffffffffU);
    const std::uint32_t edge = at(*result, 13, 13) >> 24;
    EXPECT_NEAR(edge, 128, 4);
    for (int x = 0; x < 27; ++x) {
        const std::uint32_t pixel = at(*result, x, 13);
        EXPECT_LE(pixel & 0xff, pixel >> 24);
    }
}

TEST(Pixels, ColorsNeverExceedTheirAlpha) {
    // Sharpening makes a bright line along this edge, but not brighter than
    // half see-through white.
    auto source = filled(16, 16, 0x80000000);
    for (int y = 0; y < 16; ++y) {
        for (int x = 8; x < 16; ++x) {
            source.data()[y * 16 + x] = 0x80808080;
        }
    }
    const auto result =
        fit(std::move(source), 16, 16, {.width = 45, .height = 45, .fit = Fit::icon});
    ASSERT_TRUE(result);
    for (int x = 0; x < 45; ++x) {
        const std::uint32_t pixel = at(*result, x, 20);
        EXPECT_EQ(pixel >> 24, 0x80U);
        EXPECT_LE(pixel & 0xff, 0x80U) << x;
    }
}

TEST(Pixels, CoverShowsTheMiddle) {
    auto source = filled(30, 10, 0xffff0000);
    for (int y = 0; y < 10; ++y) {
        for (int x = 10; x < 20; ++x) {
            source.data()[y * 30 + x] = 0xff00ff00;
        }
    }
    const auto same =
        fit(std::move(source), 30, 10, {.width = 10, .height = 10, .fit = Fit::cover});
    ASSERT_TRUE(same);
    EXPECT_EQ(same->width(), 10);
    EXPECT_EQ(at(*same, 0, 0), 0xff00ff00U);
    EXPECT_EQ(at(*same, 9, 9), 0xff00ff00U);
}

Fd memory_file(std::size_t bytes, unsigned seals) {
    Fd fd(memfd_create("test", MFD_CLOEXEC | MFD_ALLOW_SEALING));
    const std::vector<std::uint32_t> data(bytes / 4, 0xff010203);
    EXPECT_EQ(write(fd.get(), data.data(), bytes), static_cast<ssize_t>(bytes));
    EXPECT_EQ(fcntl(fd.get(), F_ADD_SEALS, seals), 0);
    return fd;
}

TEST(Pixels, MemoryFilesAreChecked) {
    constexpr unsigned sealed = F_SEAL_SHRINK | F_SEAL_WRITE;
    for (const int side : {8, 200}) {
        const auto bytes = static_cast<std::size_t>(side) * static_cast<std::size_t>(side) * 4;
        const auto good = Pixels::from_memory_file(memory_file(bytes, sealed).get(), side, side);
        ASSERT_TRUE(good);
        EXPECT_EQ(at(*good, side - 1, side - 1), 0xff010203U);
        EXPECT_FALSE(Pixels::from_memory_file(memory_file(bytes - 4, sealed).get(), side, side));
        EXPECT_FALSE(Pixels::from_memory_file(memory_file(bytes + 4, sealed).get(), side, side));
        // Its owner could still cut it short or change it.
        EXPECT_FALSE(Pixels::from_memory_file(memory_file(bytes, 0).get(), side, side));
        EXPECT_FALSE(Pixels::from_memory_file(memory_file(bytes, F_SEAL_WRITE).get(), side, side));
        EXPECT_FALSE(Pixels::from_memory_file(memory_file(bytes, F_SEAL_SHRINK).get(), side, side));
    }
    EXPECT_FALSE(Pixels::from_memory_file(-1, 8, 8));
    EXPECT_FALSE(Pixels::from_memory_file(memory_file(256, sealed).get(), -8, -8));
    EXPECT_FALSE(Pixels::from_memory_file(memory_file(256, sealed).get(), 1 << 30, 1 << 30));
}

const Target as_it_is{};

TEST(Raw, ConvertsEveryFormat) {
    const std::vector<std::uint8_t> argb{0x80, 0xff, 0x00, 0x40, 0xff, 1, 2, 3};
    const auto tray = from_raw({.data = argb, .width = 2, .height = 1}, as_it_is);
    ASSERT_TRUE(tray);
    EXPECT_EQ(at(*tray, 0, 0), 0x80800020U);
    EXPECT_EQ(at(*tray, 1, 0), 0xff010203U);

    // Two rows of one pixel, with padding that the last row leaves out.
    const std::vector<std::uint8_t> rgb{1, 2, 3, 99, 4, 5, 6};
    const auto opaque = from_raw(
        {.data = rgb, .width = 1, .height = 2, .stride = 4, .format = RawImage::Format::rgb},
        as_it_is);
    ASSERT_TRUE(opaque);
    EXPECT_EQ(at(*opaque, 0, 0), 0xff010203U);
    EXPECT_EQ(at(*opaque, 0, 1), 0xff040506U);

    const std::vector<std::uint8_t> rgba{0xff, 0x00, 0x40, 0x80};
    const auto clear = from_raw(
        {.data = rgba, .width = 1, .height = 1, .format = RawImage::Format::rgba}, as_it_is);
    ASSERT_TRUE(clear);
    EXPECT_EQ(at(*clear, 0, 0), 0x80800020U);
}

TEST(Raw, ReadsPicturesOfWindowsInEveryOrder) {
    struct Case {
        Order order;
        std::uint32_t given, wanted;
    };
    // Where alpha means nothing, it is 0 here.
    for (const auto [order, given, wanted] :
         {Case{Order::argb, 0x80402010, 0x80402010}, Case{Order::abgr, 0x80102040, 0x80402010},
          Case{Order::xrgb, 0x00402010, 0xff402010}, Case{Order::xbgr, 0x00102040, 0xff402010}}) {
        SCOPED_TRACE(static_cast<int>(order));
        const std::vector<std::uint32_t> pixels(std::size_t{64} * 64, given);
        const auto same = from_pixels(pixels.data(), 64, 64, order, as_it_is);
        ASSERT_TRUE(same);
        EXPECT_EQ(at(*same, 63, 63), wanted);
        // Shrinking reads the rows another way.
        const auto small =
            from_pixels(pixels.data(), 64, 64, order, {.width = 8, .height = 8, .fit = Fit::cover});
        ASSERT_TRUE(small);
        EXPECT_EQ(small->width(), 8);
        EXPECT_EQ(at(*small, 4, 4), wanted);
    }
}

TEST(Raw, RefusesSizesThatDoNotMatchTheData) {
    const std::vector<std::uint8_t> data(64);
    constexpr auto huge = std::numeric_limits<std::int64_t>::max();
    constexpr auto tiny = std::numeric_limits<std::int64_t>::min();
    const auto refused = [&](std::int64_t width, std::int64_t height, std::int64_t stride) {
        return !from_raw({.data = data, .width = width, .height = height, .stride = stride},
                         as_it_is);
    };
    EXPECT_FALSE(refused(4, 4, 0));
    EXPECT_FALSE(refused(4, 4, 16));
    EXPECT_TRUE(refused(4, 5, 0));
    EXPECT_TRUE(refused(5, 4, 0));
    EXPECT_TRUE(refused(4, 4, 15));
    EXPECT_TRUE(refused(4, 4, 17));
    EXPECT_TRUE(refused(4, 4, -16));
    EXPECT_TRUE(refused(0, 4, 0));
    EXPECT_TRUE(refused(-4, -4, 0));
    EXPECT_TRUE(refused(4, 4, huge));
    EXPECT_TRUE(refused(4, 4, tiny));
    EXPECT_TRUE(refused(huge, huge, huge));
    EXPECT_TRUE(refused(huge, 1, 0));
    EXPECT_TRUE(refused(1, huge, 0));
    EXPECT_FALSE(from_raw({.data = {}, .width = 1, .height = 1}, as_it_is));
}

TEST(Raw, ShrinksToTheSizeShown) {
    const std::vector<std::uint8_t> data(std::size_t{256} * 256 * 4, 0xff);
    const auto icon = from_raw({.data = data, .width = 256, .height = 256},
                               {.width = 24, .height = 24, .fit = Fit::icon});
    ASSERT_TRUE(icon);
    EXPECT_EQ(icon->width(), 24);
    EXPECT_EQ(at(*icon, 12, 12), 0xffffffffU);
}

// The shell does this itself, so a huge picture must not take it long.
TEST(Raw, LooksAtFewPixelsOfAHugePicture) {
    constexpr int side = 4096;
    constexpr Target small{.width = 16, .height = 16};
    // Memory that nobody has touched costs nothing until it is read.
    constexpr std::size_t bytes = std::size_t{side} * side * 4;
    void *memory = mmap(nullptr, bytes, PROT_READ | PROT_WRITE,
                        MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE, -1, 0);
    ASSERT_NE(memory, MAP_FAILED);
    madvise(memory, bytes, MADV_NOHUGEPAGE);
    const std::span data(static_cast<const std::uint8_t *>(memory), bytes);
    const auto result = from_raw(
        {.data = data, .width = side, .height = side, .format = RawImage::Format::rgba}, small);
    ASSERT_TRUE(result);
    EXPECT_EQ(result->width(), 16);
    const auto page = static_cast<std::size_t>(sysconf(_SC_PAGESIZE));
    std::vector<unsigned char> pages(bytes / page);
    ASSERT_EQ(mincore(memory, bytes, pages.data()), 0);
    const auto read = std::ranges::count_if(pages, [](auto flags) { return (flags & 1) != 0; });
    EXPECT_GT(read, 0);
    EXPECT_LT(static_cast<std::size_t>(read), pages.size() / 4);
    munmap(memory, bytes);
}

TEST(Raw, HugePicturesLookLikeSmallOnes) {
    // A disc of half see-through orange, off the middle, on blue.
    const auto draw = [](int side) {
        std::vector<std::uint8_t> data;
        for (int y = 0; y < side; ++y) {
            for (int x = 0; x < side; ++x) {
                const double across = (x + 0.5) / side - 0.4;
                const double down = (y + 0.5) / side - 0.6;
                const bool inside = across * across + down * down < 0.09;
                const std::array<std::uint8_t, 4> color{
                    static_cast<std::uint8_t>(inside ? 255 : 0),
                    static_cast<std::uint8_t>(inside ? 128 : 0),
                    static_cast<std::uint8_t>(inside ? 0 : 255),
                    static_cast<std::uint8_t>(inside ? 128 : 255)};
                data.insert(data.end(), color.begin(), color.end());
            }
        }
        return data;
    };
    constexpr int shown = 64;
    // Every pixel of a fine drawing counts for this one.
    constexpr int fine = 24;
    const auto drawing = draw(shown * fine);
    std::vector<std::array<double, 4>> wanted(std::size_t{shown} * shown);
    for (std::size_t i = 0; i < drawing.size() / 4; ++i) {
        const auto x = i % (shown * fine) / fine;
        const auto y = i / (shown * fine) / fine;
        const double alpha = drawing[i * 4 + 3];
        for (std::size_t channel = 0; channel < 4; ++channel) {
            const double value = channel == 3 ? 255 : drawing[i * 4 + channel];
            wanted[y * shown + x][channel] += value * alpha / 255 / (fine * fine);
        }
    }
    for (const int side : {shown * 4, 777, 1999, 4096}) {
        const auto data = draw(side);
        const auto result = from_raw(
            {.data = data, .width = side, .height = side, .format = RawImage::Format::rgba},
            {.width = shown, .height = shown});
        ASSERT_TRUE(result);
        double difference = 0;
        for (int i = 0; i < shown * shown; ++i) {
            const auto &colors = wanted[static_cast<std::size_t>(i)];
            const std::uint32_t pixel = result->data()[i];
            for (const auto &[shift, value] :
                 {std::pair(16U, colors[0]), std::pair(8U, colors[1]), std::pair(0U, colors[2]),
                  std::pair(24U, colors[3])}) {
                const double got = pixel >> shift & 0xff;
                ASSERT_NEAR(got, value, 64) << side << " at " << i;
                difference += std::abs(got - value);
            }
        }
        EXPECT_LT(difference / (shown * shown * 4), 0.5) << side;
    }
}

TEST(Raw, FinePatternsBecomeTheirAverage) {
    struct Pattern {
        const char *name;
        bool (*dark)(int x, int y);
        int average;
        // Patterns that do not fit into the size shown a whole number of times
        // leave a trace of themselves.
        int tolerance;
    };
    for (const auto &[name, dark, average, tolerance] :
         {Pattern{"checkerboard", [](int x, int y) { return (x + y) % 2 == 0; }, 128, 8},
          Pattern{"stripes", [](int x, int) { return x % 2 == 0; }, 128, 8},
          Pattern{"one row in eight", [](int, int y) { return y % 8 == 0; }, 223, 16},
          Pattern{"two rows in sixteen", [](int, int y) { return y % 16 / 2 == 2; }, 223, 16},
          Pattern{"one column in three", [](int x, int) { return x % 3 == 0; }, 170, 16}}) {
        for (const int side : {1000, 1024, 2048, 3001, 4096}) {
            SCOPED_TRACE(testing::Message() << name << " of " << side);
            minnow::Pixels source{.width = side, .height = side, .data = {}};
            for (int y = 0; y < side; ++y) {
                for (int x = 0; x < side; ++x) {
                    source.data.push_back(dark(x, y) ? 0xff000000U : 0xffffffffU);
                }
            }
            const auto result = from_memory(source, {.width = 64, .height = 64});
            ASSERT_TRUE(result);
            const auto [least, most] =
                std::ranges::minmax(std::span(result->data(), result->size()));
            EXPECT_EQ(least >> 24, 0xffU);
            EXPECT_NEAR(static_cast<int>(least & 0xff), average, tolerance);
            EXPECT_NEAR(static_cast<int>(most & 0xff), average, tolerance);
        }
    }
}

TEST(Raw, CutsTheMiddleOutOfAHugePicture) {
    // Red, green and blue, one after the other.
    minnow::Pixels source{.width = 3000, .height = 1000, .data = {}};
    for (int i = 0; i < source.width * source.height; ++i) {
        source.data.push_back(0xff000000U | 0xff0000U >> (i % source.width / 1000 * 8));
    }
    const auto result = from_memory(source, {.width = 20, .height = 20, .fit = Fit::cover});
    ASSERT_TRUE(result);
    EXPECT_EQ(result->width(), 20);
    EXPECT_EQ(at(*result, 1, 1), 0xff00ff00U);
    EXPECT_EQ(at(*result, 18, 18), 0xff00ff00U);
    const auto whole = from_memory(source, {.width = 30, .height = 30});
    ASSERT_TRUE(whole);
    EXPECT_EQ(whole->height(), 10);
    EXPECT_EQ(at(*whole, 3, 5), 0xffff0000U);
    EXPECT_EQ(at(*whole, 26, 5), 0xff0000ffU);
}

} // namespace
} // namespace minnow::image
