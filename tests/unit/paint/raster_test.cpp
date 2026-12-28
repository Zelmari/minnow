#include "paint/raster.hpp"

#include "paint/shade.hpp"
#include "pictures/scenes.hpp"
#include "support/picture.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdlib>
#include <gtest/gtest.h>
#include <limits>
#include <new>
#include <random>
#include <vector>

namespace {
std::size_t allocations = 0;
}

// Counts what the painter allocates. The forms for arrays end up here too.
void *operator new(std::size_t size, const std::nothrow_t &) noexcept {
    allocations++;
    return std::malloc(size);
}
void *operator new(std::size_t size) {
    if (void *memory = operator new(size, std::nothrow)) {
        return memory;
    }
    throw std::bad_alloc();
}
void operator delete(void *memory) noexcept {
    std::free(memory);
}
void operator delete(void *memory, std::size_t) noexcept {
    std::free(memory);
}

namespace minnow::paint {
namespace {

using test::Picture;

constexpr Color white{255, 255, 255}, red{255, 0, 0}, black{0, 0, 0};
constexpr Corners round(float radius) {
    return {radius, radius, radius, radius};
}
Fill solid(Color color) {
    return {.kind = Fill::Kind::solid, .color = color};
}

Pixels view(Picture &picture) {
    return {picture.pixels.data(), picture.width, picture.height, picture.width};
}

unsigned alpha_at(const Picture &picture, int x, int y) {
    return picture.at(x, y) >> 24;
}

TEST(Shade, HalfPlaneIsTheExactArea) {
    std::mt19937 random(1);
    std::uniform_real_distribution<double> any(-1, 1);
    for (int i = 0; i < 200; i++) {
        const double angle = any(random) * 3.2, distance = any(random);
        const double nx = std::cos(angle), ny = std::sin(angle);
        constexpr int steps = 200;
        int inside = 0;
        for (int y = 0; y < steps; y++) {
            for (int x = 0; x < steps; x++) {
                const double px = (x + 0.5) / steps - 0.5, py = (y + 0.5) / steps - 0.5;
                inside += px * nx + py * ny + distance < 0 ? 1 : 0;
            }
        }
        EXPECT_NEAR(shade::half_plane(static_cast<float>(distance), static_cast<float>(nx),
                                      static_cast<float>(ny)),
                    static_cast<double>(inside) / (steps * steps), 0.006)
            << "angle " << angle << " distance " << distance;
    }
}

TEST(Shade, EllipsesHaveSmoothExactEdges) {
    const auto exact = [](double px, double py, double rx, double ry) {
        constexpr int steps = 400;
        double sum = 0;
        for (int i = 0; i < steps; i++) {
            const double y = py - 0.5 + (i + 0.5) / steps, q = 1 - y * y / (ry * ry);
            const double half = q > 0 ? rx * std::sqrt(q) : 0;
            sum += std::max(0.0, std::min(px + 0.5, half) - std::max(px - 0.5, -half));
        }
        return sum / steps;
    };
    std::mt19937 random(1);
    std::uniform_real_distribution<double> any(0, 1);
    for (const auto &[rx, ry] :
         {std::pair(4.0, 4.0), {9.5, 9.5}, {40.0, 40.0}, {12.0, 10.0}, {20.0, 14.0}}) {
        for (int i = 0; i < 300; i++) {
            const double angle = any(random) * 1.57, more = (any(random) - 0.5) * 1.6;
            const double x = (rx + more) * std::cos(angle), y = (ry + more) * std::sin(angle);
            if (x < 0.5 || y < 0.5) {
                continue;
            }
            EXPECT_NEAR(shade::ellipse(static_cast<float>(x), static_cast<float>(y),
                                       static_cast<float>(1 / rx), static_cast<float>(1 / ry)),
                        exact(x, y, rx, ry), 4.0 / 255)
                << rx << "x" << ry << " at " << x << "," << y;
        }
    }
}

// Blurs the exact coverage of the box with a true Gaussian, and compares it with
// the shadow on a see-through picture.
void check_shadow(const Corners &corners, float blur, float width, float height) {
    const double deviation = static_cast<double>(blur) / 2;
    const int margin = static_cast<int>(std::ceil(blur * 2));
    Picture box(static_cast<int>(width) + 2 * margin, static_cast<int>(height) + 2 * margin);
    Picture shadow(box.width, box.height);
    const Rect rect{static_cast<float>(margin), static_cast<float>(margin), width, height};
    Raster raster;
    raster.begin(view(box));
    raster.box(rect, corners, solid(black));
    raster.end();
    // The box itself is far away, so that nothing is cut out.
    const Rect away{rect.x + 5000, rect.y, width, height};
    raster.begin(view(shadow));
    raster.shadow(away, corners, {-5000, 0, blur, 0, black});
    raster.end();

    std::vector<double> kernel;
    double sum = 0;
    for (int i = -margin * 2; i <= margin * 2; i++) {
        kernel.push_back(std::exp(-i * i / (2 * deviation * deviation)));
        sum += kernel.back();
    }
    const auto blurred = [&](const std::vector<double> &from, int w, int h) {
        std::vector<double> to(from.size());
        for (int y = 0; y < h; y++) {
            for (int x = 0; x < w; x++) {
                double total = 0;
                for (int i = std::max(0, x - 2 * margin); i <= std::min(w - 1, x + 2 * margin);
                     i++) {
                    total += from[static_cast<std::size_t>(y * w + i)] *
                             kernel[static_cast<std::size_t>(i - x + 2 * margin)];
                }
                to[static_cast<std::size_t>(x * h + y)] = total / sum;
            }
        }
        return to;
    };
    std::vector<double> exact;
    for (const std::uint32_t pixel : box.pixels) {
        exact.push_back(pixel >> 24);
    }
    exact = blurred(blurred(exact, box.width, box.height), box.height, box.width);
    double largest = 0;
    std::size_t where = 0;
    for (std::size_t i = 0; i < exact.size(); i++) {
        const double apart = std::fabs(exact[i] - (shadow.pixels[i] >> 24));
        if (apart > largest) {
            largest = apart;
            where = i;
        }
    }
    const auto stride = static_cast<std::size_t>(box.width);
    // Half a level is lost by rounding.
    EXPECT_LT(largest, 1.5) << "radius " << corners.top_left << ", blur " << blur << ", " << width
                            << "x" << height << ": " << (shadow.pixels[where] >> 24)
                            << " instead of " << exact[where] << " at "
                            << where % stride - static_cast<std::size_t>(margin) << ","
                            << where / stride - static_cast<std::size_t>(margin);
}

TEST(Raster, ShadowsAreGaussian) {
    check_shadow({}, 10, 60, 40);
    check_shadow(round(12), 10, 60, 40);
    check_shadow(round(12), 40, 60, 40);
    check_shadow(round(30), 6, 90, 60);
    check_shadow(round(30), 20, 60, 60);
    check_shadow(round(50), 4, 120, 110);
    check_shadow(round(3), 60, 8, 8);
}

// The largest corners above and below are higher than the box together.
TEST(Raster, ShadowsOfUnequalCornersAreGaussian) {
    check_shadow({40, 0, 40, 0}, 10, 90, 50);
    check_shadow({5, 45, 2, 45}, 20, 100, 50);
    check_shadow({0, 10, 0, 50}, 6, 60, 60);
}

// Counts how many of 32x32 points in each pixel are on the border.
void check_border(const Rect &rect, const float (&radii)[4], const Edges &edges) {
    struct Box {
        double x0, y0, x1, y1;
        double rx[4], ry[4]; // in the order of Corners
        bool contains(double x, double y) const {
            if (x < x0 || x >= x1 || y < y0 || y >= y1) {
                return false;
            }
            for (int i = 0; i < 4; i++) {
                const bool left = i == 0 || i == 3, top = i < 2;
                if (rx[i] <= 0 || ry[i] <= 0) {
                    continue;
                }
                const double away_x = left ? x0 + rx[i] - x : x - (x1 - rx[i]);
                const double away_y = top ? y0 + ry[i] - y : y - (y1 - ry[i]);
                if (away_x > 0 && away_y > 0 && std::hypot(away_x / rx[i], away_y / ry[i]) > 1) {
                    return false;
                }
            }
            return true;
        }
    };
    Box outer{rect.x, rect.y, rect.x + rect.width, rect.y + rect.height, {}, {}};
    Box inner{outer.x0 + edges.left,
              outer.y0 + edges.top,
              outer.x1 - edges.right,
              outer.y1 - edges.bottom,
              {},
              {}};
    for (int i = 0; i < 4; i++) {
        outer.rx[i] = outer.ry[i] = radii[i];
        inner.rx[i] = radii[i] - (i == 0 || i == 3 ? edges.left : edges.right);
        inner.ry[i] = radii[i] - (i < 2 ? edges.top : edges.bottom);
    }
    Picture picture(70, 60);
    Raster raster;
    raster.begin(view(picture));
    raster.border(rect, {radii[0], radii[1], radii[2], radii[3]}, {edges, black});
    raster.end();
    constexpr int points = 32;
    for (int y = 0; y < picture.height; y++) {
        for (int x = 0; x < picture.width; x++) {
            int inside = 0;
            for (int i = 0; i < points * points; i++) {
                const double at_x = x + (i % points + 0.5) / points;
                const double at_y = y + (i / points + 0.5) / points;
                inside += outer.contains(at_x, at_y) && !inner.contains(at_x, at_y) ? 1 : 0;
            }
            ASSERT_NEAR(picture.at(x, y) >> 24, 255.0 * inside / (points * points), 20)
                << x << "," << y;
        }
    }
}

// Where the edges are thicker than some of the corners, the others can be as large as
// the whole inside.
TEST(Raster, BordersCanHaveLargeCornersInside) {
    check_border({-21, 6.25F, 29.4F, 37.1F}, {0.7F, 22.7F, 0, 27.8F}, {8.9F, 4.3F, 2.6F, 2});
    check_border({5, 13.75F, 60, 34}, {5, 30, 3, 28}, {6.2F, 5.9F, 0.7F, 2});
    check_border({5.4F, 6.6F, 40, 40}, {3, 36, 2, 36}, {4, 4, 4, 4});
}

TEST(Raster, SharpAndSlightlyBlurredShadowsLookAlike) {
    Picture sharp(60, 60), blurred(60, 60);
    Raster raster;
    for (auto [picture, blur] : {std::pair(&sharp, 0.0F), {&blurred, 0.01F}}) {
        raster.begin(view(*picture));
        raster.shadow({110, 10.4F, 40, 40}, round(12), {-100, 0, blur, 0, black});
        raster.end();
    }
    EXPECT_LT(difference(sharp, blurred).largest, 30);
}

// Every way to divide the damage gives the same picture.
TEST(Raster, DrawsOnlyTheDamageAndAlwaysTheSame) {
    std::mt19937 random(7);
    for (const test::Scene &scene : test::scenes()) {
        Picture whole(scene.width, scene.height);
        Raster raster;
        raster.begin(view(whole));
        scene.draw(raster);
        raster.end();

        constexpr std::uint32_t untouched = 0x12345678;
        Picture parts(scene.width, scene.height, untouched);
        for (int frame = 0; frame < 6; frame++) {
            std::vector<Area> damage;
            for (int i = 0; i < 4; i++) {
                const auto pick = [&](int size) {
                    return static_cast<int>(random() % static_cast<unsigned>(size + 40)) - 20;
                };
                damage.push_back({pick(scene.width), pick(scene.height), pick(120), pick(120)});
            }
            Picture before = parts;
            raster.begin(view(parts), damage);
            scene.draw(raster);
            raster.end();
            for (int y = 0; y < scene.height; y++) {
                for (int x = 0; x < scene.width; x++) {
                    const bool damaged = std::ranges::any_of(damage, [&](const Area &area) {
                        return x >= area.x && x < area.x + area.width && y >= area.y &&
                               y < area.y + area.height;
                    });
                    ASSERT_EQ(parts.at(x, y), damaged ? whole.at(x, y) : before.at(x, y))
                        << scene.name << " at " << x << "," << y;
                }
            }
        }
    }
}

TEST(Raster, TellsWhatIsVisible) {
    std::vector<std::uint32_t> pixels(100 * 50);
    Raster raster;
    EXPECT_EQ(raster.visible().width, 0);
    const std::array<Area, 2> damage{{{10, 5, 10, 10}, {60, 20, 200, 10}}};
    raster.begin({pixels.data(), 100, 50, 100}, damage);
    EXPECT_EQ(raster.visible(), (Area{10, 5, 90, 25}));
    raster.push_clip({0, 0, 30.5F, 12}, {});
    EXPECT_EQ(raster.visible(), (Area{10, 5, 10, 7}));
    raster.push_opacity({12, 0, 50, 50}, 0.5F);
    EXPECT_EQ(raster.visible(), (Area{12, 5, 8, 7}));
    raster.push_clip({30, 0, 10, 10}, {});
    EXPECT_EQ(raster.visible().width, 0);
    raster.pop();
    raster.pop();
    raster.pop();
    EXPECT_EQ(raster.visible(), (Area{10, 5, 90, 25}));
    raster.end();
}

TEST(Raster, DamageIsKeptWithoutOverlaps) {
    Picture picture(100, 100);
    Raster raster;
    const auto covered = [&] {
        int total = 0;
        std::vector<int> times(100 * 100);
        for (const Area &area : raster.damage()) {
            for (int y = area.y; y < area.y + area.height; y++) {
                for (int x = area.x; x < area.x + area.width; x++) {
                    EXPECT_EQ(times[static_cast<std::size_t>(y * 100 + x)]++, 0);
                    total++;
                }
            }
        }
        return total;
    };
    raster.begin(view(picture), std::array<Area, 2>{{{10, 10, 20, 20}, {20, 20, 20, 20}}});
    EXPECT_EQ(covered(), 700);
    raster.begin(view(picture), std::array<Area, 2>{{{-10, -10, 20, 20}, {90, 90, 200, 200}}});
    EXPECT_EQ(covered(), 200);
    constexpr int far = std::numeric_limits<int>::max();
    raster.begin(
        view(picture),
        std::array<Area, 4>{
            {{far, 0, far, far}, {-far, -far, far, far}, {5, 5, -far, 5}, {-5, 98, far, far}}});
    EXPECT_EQ(covered(), 200);
    raster.begin(view(picture), {});
    EXPECT_EQ(covered(), 0);

    // Far too many become one.
    std::vector<Area> many;
    for (int i = 0; i < 5000; i++) {
        many.push_back({10 + i % 50, 20 + i / 100, 1, 1});
    }
    raster.begin(view(picture), many);
    EXPECT_EQ(raster.damage().size(), 1U);
    EXPECT_EQ(raster.damage()[0], (Area{10, 20, 50, 50}));
}

TEST(Raster, UsualFramesAllocateNothing) {
    Picture picture(300, 200);
    Raster raster;
    static constexpr std::array<Stop, 2> stops = {{{0, red}, {1, white}}};
    const std::array<std::uint8_t, 64> coverage{};
    const GlyphImage glyph{coverage.data(), 8, 8, 8, false, 1};
    const std::array<PlacedGlyph, 2> glyphs = {{{&glyph, 20, 20}, {&glyph, 30, 20}}};
    const std::array<std::uint32_t, 64> pixels{};
    const Image image{pixels.data(), 8, 8, 8, 1};
    const std::array<Point, 3> points = {{{10, 10}, {40, 50}, {90, 20}}};
    const auto draw = [&] {
        const std::array<Area, 2> damage = {{{0, 0, 200, 150}, {100, 50, 200, 150}}};
        raster.begin(view(picture), damage);
        raster.clear({0, 0, 300, 200}, black);
        raster.shadow({20, 20, 200, 150}, round(12), {0, 4, 20, 0, black});
        raster.box({20, 20, 200, 150}, round(12), solid(white));
        raster.box({20, 20, 200, 50}, {},
                   {.kind = Fill::Kind::linear, .angle = 30, .stops = stops});
        raster.border({20, 20, 200, 150}, round(12), {{1, 1, 1, 1}, red});
        raster.push_clip({20, 20, 200, 150}, round(12));
        raster.glyphs(glyphs, black);
        raster.image(image, {50, 50, 30, 30}, round(4), 1, nullptr);
        raster.push_opacity({50, 50, 100, 100}, 0.5F);
        raster.box({50, 50, 90, 90}, {}, solid(red));
        raster.pop();
        raster.pop();
        raster.line(points, 2, red);
        raster.area_below(points, 80, solid(red));
        raster.arc({100, 100}, 30, 5, 0, 200, true, red);
        raster.end();
    };
    draw();
    const std::size_t before = allocations;
    draw();
    draw();
    EXPECT_EQ(allocations, before);
}

TEST(Raster, GivesMemoryBack) {
    Picture picture(1000, 500);
    Raster raster;
    raster.begin(view(picture));
    raster.box({10, 10, 500, 300}, round(12), solid(white));
    raster.end();
    const std::size_t usual = raster.memory();
    EXPECT_LT(usual, 20000U);

    raster.begin(view(picture));
    raster.push_opacity({0, 0, 1000, 500}, 0.5F);
    raster.box({10, 10, 500, 300}, round(12), solid(white));
    raster.pop();
    raster.end();
    EXPECT_GT(raster.memory(), 2000000U);
    // The next frame without a group does not keep it.
    raster.begin(view(picture));
    raster.end();
    EXPECT_LT(raster.memory(), 20000U);

    raster.begin(view(picture));
    raster.shrink(); // not now
    raster.box({10, 10, 500, 300}, round(12), solid(red));
    raster.end();
    EXPECT_EQ(picture.at(100, 100), 0xffff0000);
    raster.shrink();
    EXPECT_LT(raster.memory(), 2000U);
    raster.begin(view(picture));
    raster.box({10, 10, 500, 300}, round(12), solid(white));
    raster.end();
    EXPECT_EQ(picture.at(100, 100), 0xffffffff);
}

TEST(Raster, NeedsAPictureAndAFrame) {
    Picture picture(20, 20);
    Raster raster;
    const auto draw = [&] {
        raster.pop();
        raster.push_clip({0, 0, 10, 10}, round(3));
        raster.push_opacity({0, 0, 10, 10}, 0.5F);
        raster.clear({0, 0, 20, 20}, red);
        raster.box({0, 0, 20, 20}, round(3), solid(red));
        raster.shadow({0, 0, 20, 20}, round(3), {0, 0, 4, 0, red});
        raster.arc({10, 10}, 5, 3, 0, 90, true, red);
    };
    draw();
    raster.end();
    raster.begin({nullptr, 20, 20, 20});
    draw();
    raster.begin({picture.pixels.data(), 20, 20, 10});
    draw();
    raster.begin({picture.pixels.data(), -5, 20, 20});
    draw();
    raster.end();
    EXPECT_EQ(picture.pixels, Picture(20, 20).pixels);

    // What is left open is closed at the end, also the group.
    raster.begin(view(picture));
    raster.push_opacity({0, 0, 20, 20}, 0.5F);
    raster.clear({0, 0, 20, 20}, white);
    raster.end();
    EXPECT_EQ(picture.at(5, 5), 0x80808080);
}

TEST(Raster, LeavesTheEndsOfRowsAlone) {
    std::vector<std::uint32_t> pixels(std::size_t{70} * 50, 0x55555555);
    Raster raster;
    raster.begin({pixels.data() + 3, 60, 50, 70});
    raster.clear({-10, -10, 100, 100}, red);
    raster.box({-5, -5, 100, 100}, round(9), solid(white));
    raster.end();
    for (std::size_t i = 0; i < pixels.size(); i++) {
        const bool inside = i % 70 >= 3 && i % 70 < 63;
        ASSERT_EQ(pixels[i], inside ? 0xffffffff : 0x55555555) << i;
    }
}

TEST(Raster, BoxesOfTheSameSizeAsTheirClipKeepTheirEdge) {
    Picture alone(60, 60), clipped(60, 60);
    Raster raster;
    raster.begin(view(alone));
    raster.box({10, 10, 40, 40}, round(12), solid(white));
    raster.begin(view(clipped));
    raster.push_clip({10, 10, 40, 40}, round(12));
    raster.push_clip({10, 10, 40, 40}, round(12));
    raster.box({10, 10, 40, 40}, round(12), solid(white));
    raster.end();
    EXPECT_EQ(alone.pixels, clipped.pixels);
}

TEST(Raster, ColorsMeetWithoutFringes) {
    // White fading out on white stays white, and nothing is brighter than its alpha.
    Picture picture(100, 40);
    static constexpr std::array<Stop, 2> stops = {{{0, white}, {1, {255, 255, 255, 0}}}};
    Raster raster;
    raster.begin(view(picture));
    raster.box({0, 0, 100, 20}, {}, {.kind = Fill::Kind::linear, .angle = 90, .stops = stops});
    raster.end();
    for (const std::uint32_t pixel : picture.pixels) {
        ASSERT_EQ(pixel, (pixel >> 24) * 0x01010101U);
    }
    EXPECT_GT(alpha_at(picture, 1, 1), 250U);
    EXPECT_LT(alpha_at(picture, 98, 1), 5U);
}

// Anything goes in, and nothing outside of the damage changes.
TEST(Raster, SurvivesRandomInput) {
    std::mt19937 random(3);
    constexpr float infinity = std::numeric_limits<float>::infinity();
    const auto number = [&]() -> float {
        static constexpr std::array special = {0.0F,
                                               -0.0F,
                                               1.0F,
                                               -1.0F,
                                               0.5F,
                                               1e-30F,
                                               -1e-30F,
                                               1e9F,
                                               -1e9F,
                                               3e38F,
                                               -3e38F,
                                               infinity,
                                               -infinity,
                                               1e-6F,
                                               16777216.0F,
                                               8388608.5F,
                                               std::numeric_limits<float>::quiet_NaN()};
        const auto kind = random() % 8;
        if (kind == 0) {
            return special[random() % special.size()];
        }
        const float value = static_cast<float>(random() % 100000) / 1000 - 20;
        return kind == 1 ? value * 1000 : kind == 2 ? -value : std::floor(value * 4) / 4;
    };
    const auto rect = [&] { return Rect{number(), number(), number(), number()}; };
    const auto corners = [&] { return Corners{number(), number(), number(), number()}; };
    const auto color = [&] {
        const auto value = random();
        return Color{static_cast<std::uint8_t>(value), static_cast<std::uint8_t>(value >> 8),
                     static_cast<std::uint8_t>(value >> 16),
                     static_cast<std::uint8_t>(value >> 24)};
    };
    std::vector<Stop> stops;
    std::vector<Point> points;
    const std::vector<std::uint32_t> pixels(40 * 30, 0x80402010);
    const auto fill = [&] {
        stops.clear();
        for (auto i = random() % 6; i > 0; i--) {
            stops.push_back({number(), color()});
        }
        return Fill{static_cast<Fill::Kind>(random() % 5), color(), number(), stops};
    };
    constexpr int width = 90, height = 70, edge = 1000;
    std::vector<std::uint32_t> memory(static_cast<std::size_t>(width * height + 2 * edge));
    std::vector<std::uint32_t> other(memory.size());
    Raster raster, portable(kernels_portable());
    for (int round = 0; round < 3000; round++) {
        const auto seed = random();
        for (auto [canvas, to] : {std::pair(&raster, &memory), {&portable, &other}}) {
            random.seed(seed);
            std::ranges::fill(*to, 0);
            const Area damage{static_cast<int>(random() % 40), static_cast<int>(random() % 30), 45,
                              36};
            canvas->begin({to->data() + edge, width, height, width}, {&damage, 1});
            for (int step = 0; step < 6; step++) {
                switch (random() % 11) {
                case 0:
                    canvas->push_clip(rect(), corners());
                    break;
                case 1:
                    canvas->push_opacity(rect(), number());
                    break;
                case 2:
                    canvas->pop();
                    break;
                case 3:
                    canvas->box(rect(), corners(), fill());
                    break;
                case 4:
                    canvas->border(rect(), corners(),
                                   {{number(), number(), number(), number()}, color()});
                    break;
                case 5:
                    canvas->shadow(
                        rect(), corners(),
                        {number(), number(), number(), number(), color(), random() % 2 == 0});
                    break;
                case 6: {
                    const Color tint = color();
                    canvas->image({pixels.data(), 30, 30, 40, 1}, rect(), corners(), number(),
                                  random() % 2 == 0 ? &tint : nullptr);
                    break;
                }
                case 7:
                case 8: {
                    points.clear();
                    for (auto i = random() % 6; i > 0; i--) {
                        points.push_back({number(), number()});
                    }
                    if (random() % 2 == 0) {
                        canvas->line(points, number(), color());
                    } else {
                        canvas->area_below(points, number(), fill());
                    }
                    break;
                }
                case 9:
                    canvas->arc({number(), number()}, number(), number(), number(), number(),
                                random() % 2 == 0, color());
                    break;
                default: {
                    const GlyphImage glyph{reinterpret_cast<const std::uint8_t *>(pixels.data()),
                                           20,
                                           20,
                                           80,
                                           random() % 2 == 0,
                                           1};
                    const PlacedGlyph placed{&glyph, static_cast<int>(random()) >> (random() % 32),
                                             static_cast<int>(random() % 80) - 20};
                    canvas->glyphs({&placed, 1}, color());
                    break;
                }
                }
            }
            canvas->end();
            for (std::size_t i = 0; i < to->size(); i++) {
                const int at = static_cast<int>(i) - edge, x = at % width, y = at / width;
                const bool damaged = at >= 0 && y < height && x >= damage.x &&
                                     x < damage.x + damage.width && y >= damage.y &&
                                     y < damage.y + damage.height;
                const std::uint32_t pixel = (*to)[i], alpha = pixel >> 24;
                if (!damaged) {
                    ASSERT_EQ(pixel, 0U) << "round " << round << " at " << x << "," << y;
                }
                ASSERT_TRUE((pixel & 255) <= alpha && (pixel >> 8 & 255) <= alpha &&
                            (pixel >> 16 & 255) <= alpha)
                    << "round " << round << " at " << x << "," << y << " " << std::hex << pixel;
            }
        }
        ASSERT_TRUE(memory == other) << "round " << round;
    }
}

} // namespace
} // namespace minnow::paint
