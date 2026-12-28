// How long it takes to draw common things, next to Cairo.
//
//   meson setup build-release --buildtype=release -Db_lto=true
//   meson compile -C build-release bench-paint && build-release/tests/bench/bench-paint
//
// Times are medians in microseconds. An argument selects the lines that contain it.

#include "paint/raster.hpp"
#include "support/cairo_canvas.hpp"

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <functional>
#include <memory>
#include <vector>

namespace {

using namespace minnow;
using namespace minnow::paint;

constexpr Color opaque{26, 26, 31}, clear_blue{77, 128, 204, 204}, white{255, 255, 255};
constexpr Color faint{255, 255, 255, 24};

constexpr Corners round(float radius) {
    return {radius, radius, radius, radius};
}

Fill solid(Color color) {
    return {.kind = Fill::Kind::solid, .color = color};
}

constexpr std::array<Stop, 2> shade = {{{0, {51, 51, 77, 230}}, {1, {13, 13, 26, 230}}}};

Fill gradient(Fill::Kind kind, float angle) {
    return {.kind = kind, .angle = angle, .stops = shade};
}

double median(const std::function<void()> &run) {
    using Clock = std::chrono::steady_clock;
    std::vector<double> times;
    run();
    const auto end = Clock::now() + std::chrono::milliseconds(150);
    while (times.size() < 15 || (times.size() < 20000 && Clock::now() < end)) {
        const auto start = Clock::now();
        run();
        times.push_back(std::chrono::duration<double, std::micro>(Clock::now() - start).count());
    }
    std::nth_element(times.begin(), times.begin() + static_cast<std::ptrdiff_t>(times.size() / 2),
                     times.end());
    return times[times.size() / 2];
}

// The canvas of Cairo while it is measured.
test::CairoCanvas *cairo_canvas = nullptr;

// A line of text in a real font, as glyph pictures and as Cairo's glyphs.
class Text {
  public:
    Text(const char *text, double size) {
        cairo_matrix_t font, plain;
        cairo_matrix_init_scale(&font, size, size);
        cairo_matrix_init_identity(&plain);
        cairo_font_face_t *face = cairo_toy_font_face_create("Noto Sans", CAIRO_FONT_SLANT_NORMAL,
                                                             CAIRO_FONT_WEIGHT_NORMAL);
        cairo_font_options_t *options = cairo_font_options_create();
        cairo_font_options_set_antialias(options, CAIRO_ANTIALIAS_GRAY);
        font_ = cairo_scaled_font_create(face, &font, &plain, options);
        cairo_font_options_destroy(options);
        cairo_font_face_destroy(face);
        cairo_glyph_t *glyphs = nullptr;
        int count = 0;
        cairo_scaled_font_text_to_glyphs(font_, 0, 0, text, -1, &glyphs, &count, nullptr, nullptr,
                                         nullptr);
        for (int i = 0; i < count; i++) {
            glyphs[i].x = std::round(glyphs[i].x);
            glyphs_.push_back(glyphs[i]);
            add_picture(glyphs[i]);
        }
        cairo_glyph_free(glyphs);
    }
    ~Text() { cairo_scaled_font_destroy(font_); }
    Text(const Text &) = delete;
    Text &operator=(const Text &) = delete;

    void draw(Canvas &canvas, int x, int y, Color color) {
        if (auto *cairo = cairo_canvas; cairo == &canvas) {
            moved_ = glyphs_;
            for (cairo_glyph_t &glyph : moved_) {
                glyph.x += x;
                glyph.y += y;
            }
            cairo_set_scaled_font(cairo->context(), font_);
            cairo_set_source_rgba(cairo->context(), color.red / 255.0, color.green / 255.0,
                                  color.blue / 255.0, color.alpha / 255.0);
            cairo_show_glyphs(cairo->context(), moved_.data(), static_cast<int>(moved_.size()));
            return;
        }
        placed_.clear();
        for (const Picture &picture : pictures_) {
            placed_.push_back({&picture.image, picture.x + x, picture.y + y});
        }
        canvas.glyphs(placed_, color);
    }

  private:
    struct Picture {
        std::vector<std::uint8_t> pixels;
        GlyphImage image;
        int x, y;
    };

    void add_picture(cairo_glyph_t glyph) {
        cairo_text_extents_t size;
        cairo_scaled_font_glyph_extents(font_, &glyph, 1, &size);
        const int left = static_cast<int>(std::floor(size.x_bearing + glyph.x));
        const int top = static_cast<int>(std::floor(size.y_bearing));
        const int width = static_cast<int>(std::ceil(size.width)) + 1;
        const int height = static_cast<int>(std::ceil(size.height)) + 1;
        if (size.width <= 0) {
            return;
        }
        cairo_surface_t *surface = cairo_image_surface_create(CAIRO_FORMAT_A8, width, height);
        cairo_t *cairo = cairo_create(surface);
        cairo_set_scaled_font(cairo, font_);
        glyph.x -= left;
        glyph.y -= top;
        cairo_show_glyphs(cairo, &glyph, 1);
        cairo_destroy(cairo);
        cairo_surface_flush(surface);
        const int stride = cairo_image_surface_get_stride(surface);
        const unsigned char *data = cairo_image_surface_get_data(surface);
        Picture picture{{data, data + static_cast<std::ptrdiff_t>(stride) * height}, {}, left, top};
        picture.image = {picture.pixels.data(), width, height, stride, false, 0};
        pictures_.push_back(std::move(picture));
        cairo_surface_destroy(surface);
    }

    cairo_scaled_font_t *font_;
    std::vector<cairo_glyph_t> glyphs_, moved_;
    std::vector<Picture> pictures_;
    std::vector<PlacedGlyph> placed_;
};

Text &label() {
    static Text text("Workspace 1  12:34  Volume 40%", 14.7);
    return text;
}

Text &large_label() {
    static Text text("Bluetooth headphones connected", 26);
    return text;
}

const Image &picture(int size) {
    static std::vector<std::unique_ptr<std::vector<std::uint32_t>>> kept;
    static std::vector<Image> images;
    for (const Image &image : images) {
        if (image.width == size) {
            return image;
        }
    }
    images.reserve(8);
    auto pixels = std::make_unique<std::vector<std::uint32_t>>();
    for (int i = 0; i < size * size; i++) {
        const auto alpha = static_cast<std::uint32_t>((i / size) * 255 / size);
        pixels->push_back(
            alpha << 24 |
            (alpha * static_cast<std::uint32_t>(i % size) / static_cast<std::uint32_t>(size))
                << 16 |
            alpha / 2);
    }
    images.push_back({pixels->data(), size, size, size, 0});
    kept.push_back(std::move(pixels));
    return images.back();
}

std::vector<Point> graph(int points, float width, float height) {
    std::vector<Point> result;
    for (int i = 0; i < points; i++) {
        const auto at = static_cast<float>(i) / static_cast<float>(points - 1);
        result.push_back(
            {50 + at * width, 50 + height * (0.5F - 0.4F * std::sin(at * 20) * std::cos(at * 7))});
    }
    return result;
}

// A settings popup of 400x600 at 2x scale: background, header, ten rows.
void popup(Canvas &canvas) {
    canvas.clear({0, 0, 800, 1200}, {0, 0, 0, 0});
    canvas.box({0, 0, 800, 1200}, round(32), solid({26, 26, 34, 235}));
    canvas.border({0, 0, 800, 1200}, round(32), {{2, 2, 2, 2}, faint});
    canvas.image(picture(96), {40, 40, 96, 96}, round(48), 1, nullptr);
    large_label().draw(canvas, 160, 80, white);
    for (int i = 0; i < 10; i++) {
        const float y = 180 + static_cast<float>(i) * 100;
        canvas.box({40, y, 720, 84}, round(16), solid(faint));
        canvas.image(picture(48), {60, y + 18, 48, 48}, {}, 1, nullptr);
        large_label().draw(canvas, 130, static_cast<int>(y) + 52, white);
        canvas.box({660, y + 24, 72, 36}, round(18), solid(i % 2 == 0 ? clear_blue : faint));
        canvas.box({static_cast<float>(i % 2 == 0 ? 698 : 662), y + 26, 32, 32}, round(16),
                   solid(white));
    }
}

void bar(Canvas &canvas) {
    canvas.clear({0, 0, 1920, 34}, opaque);
    for (int i = 0; i < 10; i++) {
        canvas.box({static_cast<float>(10 + i * 40), 4, 34, 26}, round(8),
                   solid(i == 2 ? clear_blue : faint));
    }
    for (int i = 0; i < 6; i++) {
        label().draw(canvas, 420 + i * 240, 22, white);
    }
}

struct Case {
    const char *name;
    std::function<void(Canvas &)> draw;
    // The part that has changed. Nothing else is drawn.
    Area damage{0, 0, 3840, 2160};
};

std::vector<Case> cases() {
    static const std::vector<Point> points = graph(100, 400, 100);
    const Rect button{10, 4, 120, 26}, panel{100, 100, 400, 600};
    return {
        {"clear a bar, 1920x34", [](Canvas &c) { c.clear({0, 0, 1920, 34}, opaque); }},
        {"clear a 4K screen", [](Canvas &c) { c.clear({0, 0, 3840, 2160}, opaque); }},
        {"button 120x26, see-through",
         [=](Canvas &c) { c.box(button, round(8), solid(clear_blue)); }},
        {"button 120x26, opaque", [=](Canvas &c) { c.box(button, round(8), solid(opaque)); }},
        {"panel 400x600, see-through",
         [=](Canvas &c) { c.box(panel, round(16), solid(clear_blue)); }},
        {"panel 400x600, opaque", [=](Canvas &c) { c.box(panel, round(16), solid(opaque)); }},
        {"panel 400x600, vertical gradient",
         [=](Canvas &c) { c.box(panel, round(16), gradient(Fill::Kind::linear, 180)); }},
        {"panel 400x600, horizontal gradient",
         [=](Canvas &c) { c.box(panel, round(16), gradient(Fill::Kind::linear, 90)); }},
        {"panel 400x600, diagonal gradient",
         [=](Canvas &c) { c.box(panel, round(16), gradient(Fill::Kind::linear, 30)); }},
        {"panel 400x600, radial gradient",
         [=](Canvas &c) { c.box(panel, round(16), gradient(Fill::Kind::radial, 0)); }},
        {"border 1 px, 120x26",
         [=](Canvas &c) { c.border(button, round(8), {{1, 1, 1, 1}, clear_blue}); }},
        {"border 1 px, 400x600",
         [=](Canvas &c) { c.border(panel, round(16), {{1, 1, 1, 1}, clear_blue}); }},
        {"shadow of 400x600, blur 24",
         [=](Canvas &c) { c.shadow(panel, round(16), {0, 0, 24, 0, {0, 0, 0, 128}}); },
         {0, 0, 600, 800}},
        {"shadow of 120x26, blur 8",
         [=](Canvas &c) { c.shadow({30, 30, 120, 26}, round(8), {0, 2, 8, 0, {0, 0, 0, 128}}); },
         {0, 0, 180, 86}},
        {"6 short labels",
         [](Canvas &c) {
             for (int i = 0; i < 6; i++) {
                 label().draw(c, 10 + i * 300, 22, white);
             }
         }},
        {"icon 48x48, same size",
         [](Canvas &c) { c.image(picture(48), {100, 100, 48, 48}, {}, 1, nullptr); }},
        {"icon 48x48, tinted",
         [](Canvas &c) { c.image(picture(48), {100, 100, 48, 48}, {}, 1, &white); }},
        {"picture 300x300 to 64x64",
         [](Canvas &c) { c.image(picture(300), {100, 100, 64, 64}, {}, 1, nullptr); }},
        {"picture 48x48 to 200x200",
         [](Canvas &c) { c.image(picture(48), {100, 100, 200, 200}, {}, 1, nullptr); }},
        {"graph line, 100 points, 400x100", [](Canvas &c) { c.line(points, 2, clear_blue); }},
        {"graph area, 100 points, 400x100",
         [](Canvas &c) { c.area_below(points, 150, gradient(Fill::Kind::linear, 180)); }},
        {"round progress, 48 px",
         [](Canvas &c) { c.arc({100, 100}, 21, 6, 0, 250, true, clear_blue); }},
        {"bar, everything", bar},
        {"bar, one label changed", bar, {900, 0, 240, 34}},
        {"popup 400x600 at 2x", popup},
        {"popup 400x600 at 2x, fading",
         [](Canvas &c) {
             c.clear({0, 0, 800, 1200}, {0, 0, 0, 0});
             c.push_opacity({0, 0, 800, 1200}, 0.5F);
             popup(c);
             c.pop();
         }},
    };
}

} // namespace

int main(int argc, char **argv) {
    constexpr int width = 3840, height = 2160;
    std::vector<std::uint32_t> pixels(std::size_t{width} * height, 0xff808080);
    std::vector<const Kernels *> versions = {&kernels_portable(), &kernels_baseline()};
    if (&best_kernels() != &kernels_baseline()) {
        versions.push_back(&best_kernels());
    }
    std::printf("%-36s", "");
    for (const Kernels *kernels : versions) {
        std::printf(" %9s", kernels->name);
    }
    std::printf(" %9s\n", "cairo");
    for (const Case &test : cases()) {
        if (argc > 1 && std::strstr(test.name, argv[1]) == nullptr) {
            continue;
        }
        std::printf("%-36s", test.name);
        for (const Kernels *kernels : versions) {
            Raster raster(*kernels);
            std::printf(" %9.1f", median([&] {
                            raster.begin({pixels.data(), width, height, width}, {&test.damage, 1});
                            test.draw(raster);
                            raster.end();
                        }));
        }
        test::CairoCanvas cairo(pixels.data(), test.damage.x + test.damage.width,
                                test.damage.y + test.damage.height, width,
                                test::CairoCanvas::Quality::usual);
        cairo_rectangle(cairo.context(), test.damage.x, test.damage.y, test.damage.width,
                        test.damage.height);
        cairo_clip(cairo.context());
        cairo_canvas = &cairo;
        std::printf(" %9.1f\n", median([&] { test.draw(cairo); }));
        cairo_canvas = nullptr;
    }
}
