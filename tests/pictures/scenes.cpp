#include "pictures/scenes.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <limits>
#include <vector>

namespace minnow::test {
namespace {

using namespace paint;

constexpr Color dark{24, 24, 32}, light{236, 236, 242}, white{255, 255, 255};
constexpr Color blue{80, 128, 208}, red{224, 64, 72}, green{72, 176, 104}, yellow{240, 200, 64};

constexpr Color fade(Color color, int alpha) {
    color.alpha = static_cast<std::uint8_t>(alpha);
    return color;
}

constexpr Corners round(float radius) {
    return {radius, radius, radius, radius};
}

Fill solid(Color color) {
    return {.kind = Fill::Kind::solid, .color = color};
}

Fill gradient(Fill::Kind kind, float angle, std::span<const Stop> stops) {
    return {.kind = kind, .angle = angle, .stops = stops};
}

void start(Canvas &canvas, Color color) {
    canvas.clear({0, 0, 4096, 4096}, color);
}

// Something like a letter "o" or "l", so that the scenes need no fonts.
struct Letter {
    static constexpr int width = 11, height = 14;
    std::array<std::uint8_t, width * height> pixels{};
    GlyphImage image;

    explicit Letter(bool ring) {
        for (int y = 0; y < height; y++) {
            for (int x = 0; x < width; x++) {
                const float dx = static_cast<float>(x) - 5, dy = (static_cast<float>(y) - 7) * 0.8F;
                const float away = ring ? std::fabs(std::sqrt(dx * dx + dy * dy) - 4) - 0.8F
                                        : std::fabs(dx + dy * 0.2F) - 0.8F;
                const float covered = std::clamp(0.5F - away, 0.0F, 1.0F);
                pixels[static_cast<std::size_t>(y * width + x)] =
                    static_cast<std::uint8_t>(covered * 255);
            }
        }
        image = {pixels.data(), width, height, width, false, ring ? 1U : 2U};
    }
    Letter(const Letter &) = delete;
    Letter &operator=(const Letter &) = delete;
};

const GlyphImage &letter(int number) {
    static const Letter ring(true), stroke(false);
    return number % 3 == 0 ? stroke.image : ring.image;
}

void write(Canvas &canvas, int x, int y, int count, Color color) {
    std::vector<PlacedGlyph> glyphs;
    for (int i = 0; i < count; i++) {
        glyphs.push_back({&letter(i), x + i * 10, y});
    }
    canvas.glyphs(glyphs, color);
}

// A round, partly see-through picture with fine and coarse details.
template <int size> const Image &photo() {
    static const auto pixels = [] {
        std::array<std::uint32_t, std::size_t{size} * size> result{};
        for (int y = 0; y < size; y++) {
            for (int x = 0; x < size; x++) {
                const float u = (static_cast<float>(x) + 0.5F) / size;
                const float v = (static_cast<float>(y) + 0.5F) / size;
                const bool check = ((x * 8 / size) + (y * 8 / size)) % 2 == 0;
                const float r = std::hypot(u - 0.5F, v - 0.5F);
                const float alpha = r > 0.48F ? 0 : r > 0.36F ? 0.5F : 1;
                const auto part = [&](float value) {
                    return static_cast<std::uint32_t>(value * alpha * 255 + 0.5F);
                };
                result[static_cast<std::size_t>(y * size + x)] =
                    part(1) << 24 | part(check ? u : 1) << 16 | part(v) << 8 |
                    part(check ? 0.2F : 0.8F);
            }
        }
        return result;
    }();
    static const Image image{pixels.data(), size, size, size, 100 + size};
    return image;
}

void boxes(Canvas &canvas) {
    start(canvas, dark);
    canvas.box({10, 10, 60, 40}, {}, solid(blue));
    canvas.box({80, 10, 60, 40}, round(8), solid(red));
    canvas.box({150, 10, 40, 40}, round(20), solid(green));
    canvas.box({200, 10, 90, 40}, {0, 8, 16, 30}, solid(yellow));
    // Radii that are too large for the box.
    canvas.box({10, 60, 60, 24}, round(100), solid(light));
    canvas.box({80, 60, 60, 30}, {40, 10, 40, 10}, solid(light));
    // See-through ones on top of each other.
    canvas.box({150, 60, 60, 50}, round(12), solid(fade(blue, 128)));
    canvas.box({180, 70, 60, 50}, round(12), solid(fade(red, 128)));
    canvas.box({210, 60, 60, 50}, round(12), solid(fade(green, 128)));
    for (int i = 0; i < 12; i++) {
        const auto size = static_cast<float>(i) * 0.75F + 0.5F;
        canvas.box({10 + static_cast<float>(i) * 11, 100, size, size}, round(size / 2),
                   solid(light));
        canvas.box({10 + static_cast<float>(i) * 11, 112, size, size}, round(1), solid(light));
    }
}

void fractions(Canvas &canvas) {
    start(canvas, dark);
    for (int i = 0; i < 8; i++) {
        const float part = static_cast<float>(i) / 8, x = 10 + static_cast<float>(i) * 30 + part;
        canvas.box({x, 10 + part, 20, 12}, {}, solid(light));
        canvas.box({x, 30 + part, 20, 12}, round(4), solid(light));
        canvas.box({x, 50, part, 12}, {}, solid(light));
        canvas.box({x + 4, 50.25F, part / 2 + 0.25F, 12.5F}, {}, solid(light));
        canvas.box({x, 70 + part, 20, 0.5F}, {}, solid(light));
        canvas.box({x, 80 + part, 20, 1.5F}, round(0.75F), solid(light));
    }
}

// Boxes that touch between two pixels.
void seams(Canvas &canvas) {
    start(canvas, dark);
    for (int i = 0; i < 10; i++) {
        const auto x = static_cast<float>(i);
        canvas.box({10 + x * 10.3F, 10, 10.3F, 30}, {}, solid(blue));
        canvas.box({10, 50 + x * 5.3F, 100, 5.3F}, {}, solid(blue));
        canvas.box({120 + x * 7.7F, 10, 7.7F, 93}, {}, solid(i % 2 == 0 ? blue : light));
    }
}

void linear_gradients(Canvas &canvas) {
    start(canvas, dark);
    static constexpr std::array<Stop, 2> two = {{{0, blue}, {1, yellow}}};
    static constexpr std::array<Stop, 4> four = {
        {{0.1F, red}, {0.4F, yellow}, {0.6F, green}, {0.9F, blue}}};
    int i = 0;
    for (const float angle : {0.0F, 90.0F, 180.0F, 270.0F, 45.0F, 120.0F, -30.0F, 725.0F}) {
        const float x = 10 + static_cast<float>(i % 4) * 70;
        const float y = 10 + static_cast<float>(i / 4) * 90;
        canvas.box({x, y, 60, 35}, round(6), gradient(Fill::Kind::linear, angle, two));
        canvas.box({x, y + 42, 60, 40}, {}, gradient(Fill::Kind::linear, angle, four));
        i++;
    }
}

void gradient_stops(Canvas &canvas) {
    start(canvas, dark);
    // Two stops at one place make a hard edge.
    static constexpr std::array<Stop, 6> flag = {{{0, red},
                                                  {1.0F / 3, red},
                                                  {1.0F / 3, white},
                                                  {2.0F / 3, white},
                                                  {2.0F / 3, blue},
                                                  {1, blue}}};
    // Fading to see-through red must not turn gray or blue on the way.
    static constexpr std::array<Stop, 2> clear = {{{0, red}, {1, {0, 0, 255, 0}}}};
    static constexpr std::array<Stop, 3> unordered = {{{0.6F, red}, {0.2F, yellow}, {1, blue}}};
    static constexpr std::array<Stop, 2> outside = {{{-0.5F, red}, {1.5F, blue}}};
    static constexpr std::array<Stop, 1> one = {{{0.5F, green}}};
    canvas.box({10, 10, 90, 30}, {}, gradient(Fill::Kind::linear, 90, flag));
    canvas.box({110, 10, 90, 30}, {}, gradient(Fill::Kind::linear, 60, flag));
    canvas.box({10, 50, 90, 30}, {}, gradient(Fill::Kind::linear, 90, clear));
    canvas.box({110, 50, 90, 30}, round(15), gradient(Fill::Kind::linear, 135, clear));
    canvas.box({10, 90, 90, 30}, {}, gradient(Fill::Kind::linear, 90, unordered));
    canvas.box({110, 90, 90, 30}, {}, gradient(Fill::Kind::linear, 90, outside));
    canvas.box({10, 130, 90, 10}, {}, gradient(Fill::Kind::linear, 90, one));
    canvas.box({110, 130, 90, 10}, {}, gradient(Fill::Kind::linear, 90, {}));
}

void round_gradients(Canvas &canvas) {
    start(canvas, dark);
    static constexpr std::array<Stop, 3> stops = {{{0, white}, {0.5F, blue}, {1, dark}}};
    static constexpr std::array<Stop, 4> wheel = {
        {{0, red}, {0.33F, green}, {0.66F, blue}, {1, red}}};
    static constexpr std::array<Stop, 4> slice = {
        {{0, yellow}, {0.3F, yellow}, {0.3F, fade(white, 40)}, {1, fade(white, 40)}}};
    canvas.box({10, 10, 80, 80}, round(10), gradient(Fill::Kind::radial, 0, stops));
    canvas.box({100, 10, 120, 50}, {}, gradient(Fill::Kind::radial, 0, stops));
    canvas.box({100, 70, 50, 70}, {}, gradient(Fill::Kind::radial, 0, wheel));
    canvas.box({10, 100, 80, 80}, round(40), gradient(Fill::Kind::conic, 0, wheel));
    canvas.box({160, 70, 60, 60}, {}, gradient(Fill::Kind::conic, 45, wheel));
    canvas.box({100, 150, 50, 30}, {}, gradient(Fill::Kind::conic, -90, wheel));
    canvas.box({160, 140, 50, 50}, round(25), gradient(Fill::Kind::conic, 20, slice));
}

void borders(Canvas &canvas) {
    start(canvas, dark);
    const auto draw = [&](Rect rect, Corners corners, Edges width, Color color) {
        canvas.border(rect, corners, {width, color});
    };
    draw({10, 10, 60, 40}, {}, {1, 1, 1, 1}, light);
    draw({80, 10, 60, 40}, round(8), {1, 1, 1, 1}, light);
    draw({150, 10, 60, 40}, round(8), {2, 2, 2, 2}, fade(blue, 160));
    draw({220, 10, 60, 40}, round(20), {4, 4, 4, 4}, yellow);
    // Widths that differ, or are missing.
    draw({10, 60, 60, 40}, round(12), {1, 2, 4, 8}, light);
    draw({80, 60, 60, 40}, round(12), {0, 0, 3, 0}, light);
    draw({150, 60, 60, 40}, round(12), {0, 0, 0, 6}, light);
    draw({220, 60, 60, 40}, {0, 20, 0, 20}, {3, 3, 3, 3}, light);
    // Between pixels, thinner than one, and thicker than the box.
    draw({10.5F, 110.5F, 60, 40}, round(8), {1, 1, 1, 1}, light);
    draw({80, 110, 60, 40}, round(8), {0.5F, 0.5F, 0.5F, 0.5F}, light);
    draw({150, 110, 60, 40}, round(8), {30, 30, 30, 30}, light);
    draw({220, 110, 60, 40}, round(4), {10, 10, 10, 10}, light);
}

void outer_shadows(Canvas &canvas) {
    start(canvas, light);
    const Color black{0, 0, 0, 160};
    const auto draw = [&](Rect rect, Corners corners, Shadow shadow) {
        canvas.shadow(rect, corners, shadow);
        canvas.box(rect, corners, solid(white));
    };
    draw({30, 30, 80, 50}, {}, {0, 0, 20, 0, black});
    draw({150, 30, 80, 50}, round(12), {0, 0, 20, 0, black});
    draw({270, 30, 80, 50}, round(25), {0, 8, 24, 0, black});
    draw({30, 120, 80, 50}, round(12), {6, 6, 0, 0, black});
    draw({150, 120, 80, 50}, round(12), {0, 0, 6, 6, black});
    draw({270, 120, 80, 50}, {0, 20, 0, 20}, {-4, 4, 12, -2, black});
    draw({30, 210, 20, 20}, round(10), {0, 0, 40, 0, black});
    draw({80, 210, 40, 40}, round(20), {0, 4, 2, 0, black});
    draw({150, 210, 80, 40}, {4, 8, 16, 20}, {10, 10, 10, 4, fade(red, 200)});
    // Without a box, the hole in the shadow can be seen.
    canvas.shadow({270.5F, 210.5F, 80, 40}, round(12), {0, 0, 16, 0, black});
}

void inner_shadows(Canvas &canvas) {
    start(canvas, light);
    const Color black{0, 0, 0, 200};
    const auto draw = [&](Rect rect, Corners corners, Shadow shadow) {
        shadow.inside = true;
        canvas.box(rect, corners, solid(white));
        canvas.shadow(rect, corners, shadow);
    };
    draw({10, 10, 80, 50}, {}, {0, 0, 12, 0, black});
    draw({100, 10, 80, 50}, round(12), {0, 0, 12, 0, black});
    draw({190, 10, 80, 50}, round(12), {0, 4, 8, 0, black});
    draw({10, 70, 80, 50}, round(12), {5, 5, 0, 0, black});
    draw({100, 70, 80, 50}, round(12), {0, 0, 8, 8, black});
    draw({190, 70, 80, 50}, round(25), {0, 0, 30, 0, black});
    // Nothing is left of the light part.
    draw({10, 130, 80, 30}, round(12), {0, 0, 4, 40, black});
    draw({100, 130, 80, 30}, {0, 15, 0, 15}, {2, 2, 6, -2, black});
}

void clips(Canvas &canvas) {
    start(canvas, dark);
    static constexpr std::array<Stop, 2> stops = {{{0, blue}, {1, yellow}}};
    canvas.push_clip({10, 10, 100, 80}, round(20));
    canvas.box({0, 0, 200, 200}, {}, gradient(Fill::Kind::linear, 45, stops));
    canvas.push_clip({50, 40, 100, 80}, round(20));
    canvas.box({0, 0, 200, 200}, {}, solid(light));
    write(canvas, 40, 44, 8, dark);
    canvas.pop();
    canvas.border({10, 10, 100, 80}, round(20), {{3, 3, 3, 3}, red});
    canvas.pop();

    canvas.push_clip({120.5F, 10.5F, 60, 30}, {});
    canvas.box({0, 0, 200, 200}, {}, solid(light));
    canvas.pop();
    canvas.push_clip({120, 50, 60, 40}, round(12));
    canvas.shadow({135, 60, 30, 15}, round(4), {0, 0, 20, 0, red});
    canvas.image(photo<32>(), {150, 60, 48, 48}, {}, 1, nullptr);
    canvas.clear({120, 80, 30, 20}, light);
    canvas.pop();
    // Clips that leave nothing.
    canvas.push_clip({10, 10, 20, 20}, {});
    canvas.push_clip({100, 10, 20, 20}, {});
    start(canvas, red);
    canvas.pop();
    canvas.pop();
}

void groups(Canvas &canvas) {
    start(canvas, dark);
    const auto pair = [&](float x, float y) {
        canvas.box({x, y, 50, 40}, round(8), solid(blue));
        canvas.box({x + 20, y + 20, 50, 40}, round(8), solid(yellow));
    };
    pair(10, 10);
    canvas.push_opacity({100, 10, 80, 70}, 0.5F);
    pair(100, 10);
    canvas.pop();
    // The clip around a group cuts the finished group.
    canvas.push_clip({190, 10, 70, 60}, round(20));
    canvas.push_opacity({180, 0, 100, 100}, 0.75F);
    pair(190, 10);
    canvas.push_opacity({180, 0, 100, 100}, 0.5F);
    canvas.box({200, 20, 50, 40}, round(12), solid(red));
    canvas.pop();
    canvas.pop();
    canvas.pop();
    canvas.push_opacity({10, 80, 80, 60}, 0);
    pair(10, 80);
    canvas.pop();
    canvas.push_opacity({100, 80, 80, 60}, 1);
    pair(100, 80);
    canvas.pop();
    canvas.push_opacity({190.5F, 80.5F, 40, 40}, 0.6F);
    pair(190, 80);
    canvas.pop();
}

void text(Canvas &canvas) {
    start(canvas, dark);
    canvas.box({0, 60, 200, 60}, {}, solid(light));
    write(canvas, 10, 10, 18, white);
    write(canvas, 10, 30, 18, fade(blue, 160));
    write(canvas, 10, 70, 18, dark);
    // Half on each background, and partly outside of the picture.
    write(canvas, -5, 53, 21, red);

    // Color glyphs keep their colors and only take on the opacity.
    const Image &image = photo<16>();
    const GlyphImage emoji{reinterpret_cast<const std::uint8_t *>(image.pixels),
                           image.width,
                           image.height,
                           image.stride * 4,
                           true,
                           3};
    const std::array<PlacedGlyph, 2> glyphs = {{{&emoji, 20, 95}, {&emoji, 45, 95}}};
    canvas.glyphs(glyphs, red);
    const std::array<PlacedGlyph, 2> pale = {{{&emoji, 80, 95}, {&emoji, 105, 95}}};
    canvas.glyphs(pale, fade(red, 100));
}

void images(Canvas &canvas) {
    start(canvas, light);
    const auto draw = [&](const Image &image, Rect rect, float radius = 0, float opacity = 1,
                          const Color *tint = nullptr) {
        canvas.image(image, rect, round(radius), opacity, tint);
    };
    const Image &large = photo<128>(), &small = photo<16>(), &icon = photo<48>();
    draw(icon, {10, 10, 48, 48});
    draw(icon, {70, 10, 48, 48}, 12);
    draw(icon, {130, 10, 48, 48}, 0, 0.5F);
    draw(icon, {190, 10, 48, 48}, 0, 1, &red);
    // Smaller, larger, stretched and between pixels.
    draw(large, {10, 70, 64, 64});
    draw(large, {85, 70, 40, 40});
    draw(large, {130, 70, 17, 17});
    draw(large, {155, 70, 80, 30}, 10);
    draw(small, {10, 145, 64, 64});
    draw(small, {85, 145, 100, 40}, 20);
    draw(small, {190.5F, 110.5F, 24, 24});
    draw(icon, {190.25F, 140.75F, 48, 48});
    draw(small, {85, 190, 30, 20}, 0, 0.6F, &blue);
}

void lines(Canvas &canvas) {
    start(canvas, dark);
    std::vector<Point> graph;
    for (int i = 0; i <= 40; i++) {
        const auto at = static_cast<float>(i);
        graph.push_back({10 + at * 5, 45 - 25 * std::sin(at * 0.45F) * std::cos(at * 0.11F)});
    }
    canvas.line(graph, 2, blue);
    const std::array<Point, 3> corner = {{{20, 140}, {60, 90}, {100, 140}}};
    canvas.line(corner, 14, fade(red, 128));
    const std::array<Point, 3> sharp = {{{120, 90}, {170, 97}, {120, 104}}};
    canvas.line(sharp, 6, fade(yellow, 200));
    for (int i = 0; i < 9; i++) {
        const float angle = static_cast<float>(i) * 0.3927F;
        const std::array<Point, 2> spoke = {
            {{160, 135}, {160 + 22 * std::cos(angle), 135 - 22 * std::sin(angle)}}};
        canvas.line(spoke, static_cast<float>(i % 3 + 1) * 0.5F, light);
    }
    const std::array<Point, 1> dot = {{{200, 130}}};
    canvas.line(dot, 12, green);
    const std::array<Point, 2> flat = {{{190, 100.5F}, {212, 100.5F}}};
    canvas.line(flat, 1, light);
}

void areas(Canvas &canvas) {
    start(canvas, dark);
    static constexpr std::array<Stop, 2> stops = {{{0, blue}, {1, fade(blue, 20)}}};
    std::vector<Point> graph;
    for (int i = 0; i <= 40; i++) {
        const auto at = static_cast<float>(i);
        graph.push_back({10 + at * 5, 35 - 20 * std::sin(at * 0.45F) * std::cos(at * 0.11F)});
    }
    canvas.area_below(graph, 70, gradient(Fill::Kind::linear, 180, stops));
    canvas.line(graph, 1.5F, blue);
    // Around the base line, both sides are filled.
    for (Point &point : graph) {
        point.y += 75;
    }
    canvas.area_below(graph, 110, solid(fade(green, 200)));
    const std::array<Point, 4> steps = {{{10.5F, 160}, {80, 140.25F}, {80, 150.5F}, {150, 145}}};
    canvas.area_below(steps, 165.5F, solid(light));
    const std::array<Point, 5> peaks = {
        {{160, 165}, {165, 135}, {170, 164}, {172, 138}, {200, 165}}};
    canvas.area_below(peaks, 165, solid(yellow));
}

void arcs(Canvas &canvas) {
    start(canvas, dark);
    canvas.arc({45, 45}, 30, 8, 0, 360, false, fade(white, 40));
    canvas.arc({45, 45}, 30, 8, 0, 250, true, blue);
    canvas.arc({125, 45}, 30, 8, 0, 250, false, blue);
    canvas.arc({205, 45}, 30, 3, -45, 90, true, red);
    canvas.arc({205, 45}, 22, 6, 180, -120, false, yellow);
    canvas.arc({205, 45}, 10, 1, 0, 1000, false, light);
    canvas.arc({45, 125}, 15, 30, 30, 100, false, green);
    canvas.arc({125.5F, 125.25F}, 30, 1.5F, 10, 340, true, light);
    canvas.arc({205, 125}, 30, 10, 0, 180, true, fade(red, 128));
    canvas.arc({205, 125}, 30, 10, 200, 2, false, light);
    canvas.arc({205, 125}, 12, 4, 90, 180, false, light);
}

// What a real window looks like.
void popup(Canvas &canvas) {
    start(canvas, {52, 70, 96});
    const Rect window{20, 16, 260, 200};
    static constexpr std::array<Stop, 2> back = {{{0, {44, 44, 58, 240}}, {1, {28, 28, 38, 240}}}};
    static constexpr std::array<Stop, 2> accent = {{{0, {96, 148, 232}}, {1, {160, 104, 220}}}};
    canvas.shadow(window, round(14), {0, 6, 24, 0, {0, 0, 0, 128}});
    canvas.box(window, round(14), gradient(Fill::Kind::linear, 180, back));
    canvas.border(window, round(14), {{1, 1, 1, 1}, fade(white, 28)});
    canvas.push_clip(window, round(14));
    canvas.image(photo<128>(), {32, 28, 40, 40}, round(8), 1, nullptr);
    write(canvas, 84, 32, 14, light);
    write(canvas, 84, 50, 10, fade(light, 150));
    for (int i = 0; i < 3; i++) {
        const float y = 84 + static_cast<float>(i) * 32;
        canvas.box({32, y, 236, 26}, round(8), solid(fade(white, i == 0 ? 30 : 12)));
        write(canvas, 60, static_cast<int>(y) + 6, 9, light);
        canvas.image(photo<16>(), {38, y + 5, 16, 16}, {}, 1, nullptr);
        canvas.box({232, y + 6, 28, 14}, round(7),
                   i == 0 ? gradient(Fill::Kind::linear, 90, accent) : solid(fade(white, 40)));
        canvas.box({i == 0 ? 247.0F : 233.0F, y + 7, 12, 12}, round(6), solid(white));
    }
    canvas.box({32, 192, 236, 6}, round(3), solid(fade(white, 30)));
    canvas.box({32, 192, 150.4F, 6}, round(3), gradient(Fill::Kind::linear, 90, accent));
    canvas.pop();
}

void bar(Canvas &canvas) {
    start(canvas, {52, 70, 96});
    canvas.box({0, 0, 400, 32}, {}, solid({24, 24, 32, 230}));
    for (int i = 0; i < 4; i++) {
        const float x = 8 + static_cast<float>(i) * 32;
        canvas.box({x, 4, 28, 24}, round(6), solid(i == 1 ? blue : fade(white, 20)));
        write(canvas, static_cast<int>(x) + 9, 9, 1, white);
    }
    write(canvas, 170, 9, 7, white);
    canvas.arc({300, 16}, 9, 3, 0, 360, false, fade(white, 50));
    canvas.arc({300, 16}, 9, 3, 0, 230, true, green);
    write(canvas, 316, 9, 5, white);
    canvas.box({0, 31, 400, 1}, {}, solid(fade(white, 30)));
}

// Numbers that make no sense. Only what is drawn first and last may show.
void nonsense(Canvas &canvas) {
    start(canvas, dark);
    canvas.box({10, 10, 40, 40}, round(8), solid(blue));
    constexpr float infinity = std::numeric_limits<float>::infinity();
    constexpr float nothing = std::numeric_limits<float>::quiet_NaN();
    static constexpr std::array<Stop, 2> stops = {{{0, red}, {1, yellow}}};
    canvas.box({nothing, 0, 100, 100}, {}, solid(red));
    canvas.box({0, 0, nothing, 100}, {}, solid(red));
    canvas.box({0, 0, -50, 50}, {}, solid(red));
    canvas.box({10, 10, 0, 40}, round(8), solid(red));
    canvas.box({infinity, 0, infinity, 40}, {}, solid(red));
    canvas.box({1e30F, 1e30F, 1e30F, 1e30F}, round(1e30F), gradient(Fill::Kind::conic, 1, stops));
    canvas.border({0, 0, 100, 60}, round(-4), {{-1, nothing, 0, -infinity}, red});
    canvas.shadow({0, 0, nothing, 10}, {}, {0, 0, 10, 0, red});
    canvas.shadow({60, 10, 20, 20}, {}, {infinity, 0, 10, 0, red});
    canvas.line(std::array<Point, 2>{{{nothing, 0}, {0, nothing}}}, 5, red);
    canvas.line(std::array<Point, 2>{{{0, 0}, {50, 50}}}, -5, red);
    canvas.arc({40, 40}, nothing, 5, 0, 360, true, red);
    canvas.arc({40, 40}, 20, 5, nothing, 90, true, red);
    canvas.arc({40, 40}, 20, 5, 0, 0, true, red);
    canvas.image({}, {0, 0, 50, 50}, {}, 1, nullptr);
    canvas.image(photo<16>(), {0, 0, 50, 50}, {}, nothing, nullptr);
    canvas.pop();
    canvas.box({60, 10, 40, 40}, {-5, nothing, 0, 12}, solid(green));
}

} // namespace

std::span<const Scene> scenes() {
    static constexpr std::array all = {
        Scene{"boxes", 300, 130, boxes},
        Scene{"fractions", 260, 95, fractions},
        Scene{"seams", 210, 115, seams},
        Scene{"linear-gradients", 290, 190, linear_gradients},
        Scene{"gradient-stops", 210, 150, gradient_stops},
        Scene{"round-gradients", 230, 200, round_gradients},
        Scene{"borders", 290, 160, borders},
        Scene{"outer-shadows", 380, 280, outer_shadows},
        Scene{"inner-shadows", 280, 170, inner_shadows},
        Scene{"clips", 200, 130, clips},
        Scene{"groups", 270, 150, groups},
        Scene{"text", 200, 120, text},
        Scene{"images", 250, 220, images},
        Scene{"lines", 220, 165, lines},
        Scene{"areas", 220, 175, areas},
        Scene{"arcs", 250, 170, arcs},
        Scene{"popup", 300, 240, popup},
        Scene{"bar", 400, 40, bar},
        Scene{"nonsense", 110, 60, nonsense},
    };
    return all;
}

} // namespace minnow::test
