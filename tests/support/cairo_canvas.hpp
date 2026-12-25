#pragma once

#include "paint/canvas.hpp"
#include "support/picture.hpp"

#include <cairo.h>
#include <functional>
#include <vector>

namespace minnow::test {

// Draws with Cairo, to compare with. What Cairo cannot do by itself is worked
// out pixel by pixel in the most exact way, which is slow: conic gradients,
// gradients between colors of different opacity, and shadows.
class CairoCanvas final : public paint::Canvas {
  public:
    enum class Quality {
        best,  // as exact as Cairo can, with a true Gaussian for shadows
        usual, // Cairo's defaults, with three box blurs for shadows
    };
    explicit CairoCanvas(Picture &picture, Quality quality = Quality::best);
    CairoCanvas(std::uint32_t *pixels, int width, int height, int stride,
                Quality quality = Quality::best);
    ~CairoCanvas() override;
    CairoCanvas(const CairoCanvas &) = delete;
    CairoCanvas &operator=(const CairoCanvas &) = delete;

    cairo_t *context() { return cairo_; }

    void push_clip(const paint::Rect &rect, const paint::Corners &corners) override;
    void push_opacity(const paint::Rect &bounds, float opacity) override;
    void pop() override;
    void clear(const paint::Area &area, paint::Color color) override;
    void box(const paint::Rect &rect, const paint::Corners &corners,
             const paint::Fill &fill) override;
    void border(const paint::Rect &rect, const paint::Corners &corners,
                const paint::Border &border) override;
    void shadow(const paint::Rect &rect, const paint::Corners &corners,
                const paint::Shadow &shadow) override;
    void glyphs(std::span<const paint::PlacedGlyph> glyphs, paint::Color color) override;
    void image(const paint::Image &image, const paint::Rect &rect, const paint::Corners &corners,
               float opacity, const paint::Color *tint) override;
    void line(std::span<const paint::Point> points, float width, paint::Color color) override;
    void area_below(std::span<const paint::Point> points, float base,
                    const paint::Fill &fill) override;
    void arc(paint::Point center, float radius, float width, float from, float sweep,
             bool round_ends, paint::Color color) override;

  private:
    struct Box {
        double x, y, width, height;
        double radius_x[4], radius_y[4];
    };
    void prepare(cairo_t *cairo) const;
    static Box make_box(const paint::Rect &rect, const paint::Corners &corners);
    void trace(cairo_t *cairo, const Box &box);
    void set_color(paint::Color color, double opacity = 1);
    // Returns false if there is nothing to draw.
    bool set_fill(const paint::Fill &fill, const paint::Rect &rect);
    // Fills or strokes what `trace` has drawn into the context, with the source of cairo_.
    // Cairo has only 15 steps from one row to the next, so for the best quality this
    // draws a mask that is several times as high and averages it.
    void paint_path(const std::function<void(cairo_t *)> &trace);
    // How much of each pixel is covered, 0 to 1.
    std::vector<float> coverage(const std::function<void(cairo_t *)> &trace, bool clipped);
    std::vector<float> coverage(const Box &box);
    // Uses the source of cairo_ where the mask is.
    void paint_mask(const std::vector<float> &mask);

    cairo_surface_t *surface_;
    cairo_t *cairo_;
    int width_, height_;
    Quality quality_;
    std::vector<double> groups_; // opacity, or -1 for a clip
    std::vector<Box> clips_;
    std::vector<std::size_t> first_clips_ = {0}; // for each open group
};

} // namespace minnow::test
