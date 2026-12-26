#pragma once

#include "paint/canvas.hpp"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <vector>

// Just enough of a canvas to see text: glyphs and plain rectangles.
class TestCanvas final : public minnow::paint::Canvas {
  public:
    struct Drawn {
        int x, y, width, height;
        bool colored;
        minnow::paint::Color color;
        std::uint64_t id;
    };
    struct Box {
        minnow::paint::Rect rect;
        minnow::paint::Color color;
    };

    TestCanvas(int width, int height, std::uint32_t background = 0xff181820)
        : width(width), height(height),
          pixels(static_cast<std::size_t>(width) * static_cast<std::size_t>(height), background) {}

    int width, height;
    std::vector<std::uint32_t> pixels; // premultiplied ARGB
    std::vector<Drawn> drawn;
    std::vector<Box> boxes;
    minnow::paint::Area seen = Canvas::visible();

    minnow::paint::Area visible() const override { return seen; }
    void glyphs(std::span<const minnow::paint::PlacedGlyph> glyphs,
                minnow::paint::Color color) override {
        for (const auto &[image, left, top] : glyphs) {
            drawn.push_back(
                {left, top, image->width, image->height, image->colored, color, image->id});
            for (int y = 0; y < image->height; ++y)
                for (int x = 0; x < image->width; ++x) {
                    const auto *pixel = image->data + y * image->stride +
                                        static_cast<std::ptrdiff_t>(x) * (image->colored ? 4 : 1);
                    if (image->colored)
                        blend(left + x, top + y, pixel[2], pixel[1], pixel[0], pixel[3]);
                    else
                        cover(left + x, top + y, color, static_cast<float>(*pixel) / 255);
                }
        }
    }
    void box(const minnow::paint::Rect &rect, const minnow::paint::Corners &,
             const minnow::paint::Fill &fill) override {
        boxes.push_back({rect, fill.color});
        const auto overlap = [](float from, float to, int at) {
            return std::clamp(std::min(to, static_cast<float>(at + 1)) -
                                  std::max(from, static_cast<float>(at)),
                              0.0F, 1.0F);
        };
        for (int y = std::max(0, static_cast<int>(rect.y));
             y < height && static_cast<float>(y) < rect.y + rect.height; ++y)
            for (int x = std::max(0, static_cast<int>(rect.x));
                 x < width && static_cast<float>(x) < rect.x + rect.width; ++x)
                cover(x, y, fill.color,
                      overlap(rect.x, rect.x + rect.width, x) *
                          overlap(rect.y, rect.y + rect.height, y));
    }

    void push_clip(const minnow::paint::Rect &, const minnow::paint::Corners &) override {}
    void push_opacity(const minnow::paint::Rect &, float) override {}
    void pop() override {}
    void clear(const minnow::paint::Area &, minnow::paint::Color) override {}
    void border(const minnow::paint::Rect &, const minnow::paint::Corners &,
                const minnow::paint::Border &) override {}
    void shadow(const minnow::paint::Rect &, const minnow::paint::Corners &,
                const minnow::paint::Shadow &) override {}
    void image(const minnow::paint::Image &, const minnow::paint::Rect &,
               const minnow::paint::Corners &, float, const minnow::paint::Color *) override {}
    void line(std::span<const minnow::paint::Point>, float, minnow::paint::Color) override {}
    void area_below(std::span<const minnow::paint::Point>, float,
                    const minnow::paint::Fill &) override {}
    void arc(minnow::paint::Point, float, float, float, float, bool,
             minnow::paint::Color) override {}

  private:
    void cover(int x, int y, minnow::paint::Color color, float coverage) {
        const float alpha = coverage * static_cast<float>(color.alpha) / 255;
        const auto part = [&](std::uint8_t channel) {
            return static_cast<std::uint8_t>(std::lround(static_cast<float>(channel) * alpha));
        };
        blend(x, y, part(color.red), part(color.green), part(color.blue),
              static_cast<std::uint8_t>(std::lround(alpha * 255)));
    }
    void blend(int x, int y, unsigned red, unsigned green, unsigned blue, unsigned alpha) {
        if (x < 0 || y < 0 || x >= width || y >= height)
            return;
        auto &pixel = pixels[static_cast<std::size_t>(y) * static_cast<std::size_t>(width) +
                             static_cast<std::size_t>(x)];
        const auto mix = [&](unsigned shift, unsigned channel) {
            const auto below = (pixel >> shift) & 0xffU;
            return std::min(255U, channel + (below * (255 - alpha) + 127) / 255) << shift;
        };
        pixel = mix(24, alpha) | mix(16, red) | mix(8, green) | mix(0, blue);
    }
};
