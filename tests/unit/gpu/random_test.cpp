// Random drawings compared with those of Raster.
#include "devices.hpp"
#include "paint/color.hpp"
#include "paint/raster.hpp"

#include <algorithm>
#include <array>
#include <cstdio>
#include <cstdlib>
#include <limits>
#include <random>
#include <string>
#include <vector>

namespace minnow::gpu {
namespace {

using namespace paint;
using test::Picture;

constexpr int width = 200, height = 150;

struct Random {
    std::mt19937 engine;
    int roll(int below) { return static_cast<int>(engine() % static_cast<unsigned>(below)); }
    float number(float from, float to) {
        return from + (to - from) * static_cast<float>(roll(10001)) / 10000;
    }
    std::uint8_t level() { return static_cast<std::uint8_t>(roll(256)); }
    float place() {
        switch (roll(40)) {
        case 0:
            return 1e9F;
        case 1:
            return -1e9F;
        case 2:
            return std::numeric_limits<float>::quiet_NaN();
        case 3:
            return 1e30F;
        default:
            // Whole, or as at a scale of 1.25 and 1.5.
            constexpr std::array<float, 3> scales = {1, 1.25F, 1.5F};
            return static_cast<float>(roll(160) - 20) * scales[static_cast<std::size_t>(roll(3))];
        }
    }
    Rect rect(float smallest = 0) {
        const float x = place(), y = place();
        const float w = roll(4) == 0 ? place() : number(smallest, 120);
        const float h = roll(4) == 0 ? place() : number(smallest, 120);
        return {x, y, std::max(w, smallest), std::max(h, smallest)};
    }
    Point point() {
        const float x = number(-20, width + 20);
        return {x, number(-20, height + 20)};
    }
    Corners corners() {
        if (roll(2) == 0) {
            return {};
        }
        Corners result;
        result.top_left = number(0, 40);
        result.top_right = number(0, 40);
        result.bottom_right = roll(3) == 0 ? 0 : number(0, 40);
        result.bottom_left = number(0, 200);
        return result;
    }
    Color color() {
        Color result{level(), 0, 0};
        result.green = level();
        result.blue = level();
        result.alpha = roll(2) == 0 ? std::uint8_t{255} : level();
        return result;
    }
};

class RandomTest : public GpuTest {
  protected:
    using GpuTest::draw;

    RandomTest() {
        for (std::size_t i = 0; i < photo.pixels.size(); i++) {
            photo.pixels[i] = premultiplied(
                {static_cast<std::uint8_t>(i * 7), 90, static_cast<std::uint8_t>(i / 150 * 2),
                 i % 3 == 0 ? std::uint8_t{255} : static_cast<std::uint8_t>(i)});
        }
        for (std::size_t i = 0; i < coverage.size(); i++) {
            coverage[i] = static_cast<std::uint8_t>(i * 13);
        }
    }

    // The first steps of the drawing with this number. Returns what the last one was.
    std::string paint(paint::Canvas &canvas, int seed, int steps) {
        Random random{std::mt19937(static_cast<unsigned>(seed))};
        std::string last;
        canvas.clear({0, 0, width, height}, {200, 210, 220});
        int open = 0;
        for (int i = 0; i < steps; i++) {
            const int kind = random.roll(12);
            last = step(canvas, random, kind);
            open += kind < 2 ? 1 : 0;
            if (kind == 2 && open > 0) {
                canvas.pop();
                open--;
            }
        }
        while (open-- > 0) {
            canvas.pop();
        }
        return last;
    }

    std::string step(paint::Canvas &canvas, Random &random, int kind) {
        // An image that is made more than 64 times smaller is only sampled by the GPU.
        const Rect rect = random.rect(kind == 7 ? 3 : 0);
        const Corners corners = random.corners();
        const Color color = random.color();
        std::vector<Stop> stops;
        for (const float from : {0.0F, 0.3F, 0.5F}) {
            const float at = random.number(from, from + 0.5F);
            stops.push_back({at, random.color()});
        }
        const Fill fill{.kind = static_cast<Fill::Kind>(1 + random.roll(4)),
                        .color = color,
                        .angle = random.number(0, 360),
                        .stops = stops};
        const float opacity = random.number(0, 1.1F);
        const std::vector<Point> points = {random.point(), random.point(), random.point()};
        std::string name;
        switch (kind) {
        case 0:
            name = "clip";
            canvas.push_clip(rect, corners);
            break;
        case 1:
            name = "group";
            canvas.push_opacity(rect, opacity);
            break;
        case 2:
            name = "pop";
            break;
        case 3: {
            name = "border";
            Edges edges;
            edges.top = random.number(0, 9);
            edges.right = random.number(0, 9);
            edges.bottom = random.number(0, 3);
            edges.left = random.number(0, 3);
            canvas.border(rect, corners, {edges, color});
            break;
        }
        case 4: {
            name = "shadow";
            Shadow shadow;
            shadow.x = random.number(-9, 9);
            shadow.y = random.number(-9, 9);
            shadow.blur = random.number(0, 40);
            shadow.spread = random.number(-9, 9);
            shadow.color = color;
            shadow.inside = random.roll(2) == 0;
            canvas.shadow(rect, corners, shadow);
            break;
        }
        case 5: {
            name = "glyphs";
            const GlyphImage glyph{coverage.data(), 40, 30, 40, false, 3};
            const std::array<PlacedGlyph, 2> placed = {
                {{&glyph, random.roll(220) - 30, 50}, {&glyph, 90, random.roll(170) - 20}}};
            canvas.glyphs(placed, color);
            break;
        }
        case 6:
            name = "line";
            canvas.line(points, random.number(0, 9), color);
            break;
        case 7:
            name = "image";
            canvas.image({photo.pixels.data(), photo.width, photo.height, photo.width, 9}, rect,
                         corners, opacity, random.roll(2) == 0 ? &color : nullptr);
            break;
        case 8:
            name = "area below";
            canvas.area_below(points, random.number(0, height), fill);
            break;
        case 9: {
            name = "arc";
            const float radius = random.number(0, 60), thick = random.number(0, 20);
            const float from = random.number(0, 360), sweep = random.number(-400, 400);
            canvas.arc(points[0], radius, thick, from, sweep, random.roll(2) == 0, color);
            break;
        }
        case 10:
            name = "clear";
            canvas.clear({random.roll(width), 40, 1 + random.roll(80), 60}, color);
            break;
        default:
            name = "box";
            canvas.box(rect, corners, fill);
        }
        char text[200];
        std::snprintf(text, sizeof text, "%s %g,%g %gx%g, corners %g %g %g %g", name.c_str(),
                      static_cast<double>(rect.x), static_cast<double>(rect.y),
                      static_cast<double>(rect.width), static_cast<double>(rect.height),
                      static_cast<double>(corners.top_left), static_cast<double>(corners.top_right),
                      static_cast<double>(corners.bottom_right),
                      static_cast<double>(corners.bottom_left));
        return text;
    }

    Picture photo{150, 90};
    std::vector<std::uint8_t> coverage = std::vector<std::uint8_t>(std::size_t{40} * 30);
};

// Each drawing rounds a little, and twelve of them add up.
TEST_P(RandomTest, DrawsLikeRaster) {
    // More of them find more: SEEDS=30000 takes about a minute.
    const char *wanted = std::getenv("SEEDS"); // NOLINT(concurrency-mt-unsafe)
    const int seeds = wanted != nullptr ? std::atoi(wanted) : 300;
    constexpr int all_steps = 12, accepted = 6;
    int bad = 0;
    for (int seed = 1; seed <= seeds && bad < 10; seed++) {
        std::string last;
        const auto compare = [&](int steps) {
            Picture expected(width, height);
            Raster raster;
            raster.begin(view(expected));
            last = paint(raster, seed, steps);
            raster.end();
            const Picture seen =
                draw(width, height, [&](Canvas &canvas) { paint(canvas, seed, steps); });
            return test::difference(seen, expected, accepted);
        };
        if (compare(all_steps).largest <= accepted) {
            continue;
        }
        bad++;
        int steps = 1;
        while (steps < all_steps && compare(steps).largest <= accepted) {
            steps++;
        }
        const auto found = compare(steps);
        ADD_FAILURE() << "seed " << seed << ", step " << steps << ": " << found.largest
                      << " levels at " << found.x << "," << found.y << ", " << found.pixels
                      << " pixels, " << last;
    }
}

MINNOW_ON_EVERY_DEVICE(RandomTest);

} // namespace
} // namespace minnow::gpu
