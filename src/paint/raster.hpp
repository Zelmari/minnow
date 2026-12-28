#pragma once

#include "paint/canvas.hpp"
#include "paint/kernels.hpp"
#include "paint/shapes.hpp"

#include <cstddef>
#include <cstdint>
#include <memory>
#include <span>
#include <vector>

namespace minnow::paint {

// A block of memory to draw into: premultiplied ARGB, 32 bits for each pixel.
struct Pixels {
    std::uint32_t *data = nullptr;
    int width = 0, height = 0;
    int stride = 0; // pixels from one row to the next
};

// Draws on the CPU.
//
//   raster.begin(pixels, damage);
//   raster.clear(...); raster.box(...); ...
//   raster.end();
//
// One Raster can serve all windows, one after the other. It keeps a few rows of
// working memory between frames, so usual frames allocate nothing. Only
// push_opacity() needs more: a copy of the part it fades, kept until a frame
// goes by without one.
//
// A pixel gets the same color no matter how the damage is divided, so a window
// can redraw only what has changed.
//
// Positions may be anything, also infinite or not a number. Shapes that make no
// sense are not drawn. If memory runs out, the content of push_opacity() is
// left out.
//
// The formulas are in shade.hpp.
class Raster final : public Canvas {
  public:
    Raster() : Raster(best_kernels()) {}
    explicit Raster(const Kernels &kernels) : kernels_(kernels) {}
    Raster(const Raster &) = delete;
    Raster &operator=(const Raster &) = delete;

    // Starts a frame that changes nothing outside the damaged areas. They may
    // overlap and reach outside the picture. The pixels must stay until end().
    void begin(const Pixels &target, std::span<const Area> damage);
    void begin(const Pixels &target);
    // Ends the frame, and closes clips and groups that are still open.
    void end();

    // The areas of this frame without overlaps. A long list is replaced by one
    // area around all of them.
    std::span<const Area> damage() const { return damage_; }

    // Frees the working memory. The next frame gets it back by itself.
    void shrink() noexcept;
    // Bytes held between frames.
    std::size_t memory() const noexcept;

    void push_clip(const Rect &rect, const Corners &corners) override;
    void push_opacity(const Rect &bounds, float opacity) override;
    void pop() override;
    Area visible() const override;

    void clear(const Area &area, Color color) override;
    void box(const Rect &rect, const Corners &corners, const Fill &fill) override;
    void border(const Rect &rect, const Corners &corners, const Border &border) override;
    void shadow(const Rect &rect, const Corners &corners, const Shadow &shadow) override;
    void glyphs(std::span<const PlacedGlyph> glyphs, Color color) override;
    void image(const Image &image, const Rect &rect, const Corners &corners, float opacity,
               const Color *tint) override;
    void line(std::span<const Point> points, float width, Color color) override;
    void area_below(std::span<const Point> points, float base, const Fill &fill) override;
    void arc(Point center, float radius, float width, float from, float sweep, bool round_ends,
             Color color) override;

  private:
    class Source;
    class PixelSource;
    class GradientSource;
    class ImageSource;

    // What fills a shape: one color, or the source if there is one.
    struct Paint {
        std::uint32_t color = 0; // premultiplied
        Source *source = nullptr;
        int level = 255;     // fades the source
        bool tinted = false; // use the color, with the alpha of the source
    };

    // Everything that push and pop change.
    struct State {
        Area bounds;                // nothing outside is visible
        Pixels target;              // the picture or a layer
        int x = 0, y = 0;           // where the target begins in the picture
        std::size_t first_clip = 0; // earlier ones apply to the finished group
        std::size_t clips = 0;
        int level = 255; // of the group
        bool group = false;
    };

    struct Layer {
        std::unique_ptr<std::uint32_t[]> pixels;
        std::size_t size = 0;
    };

    std::uint32_t *at(int x, int y) const;
    void add_damage(const Area &area, std::size_t first);
    // Clips that matter somewhere in this area.
    bool is_clipped(const Area &area) const;
    // Limits the span to the clips. Returns how many rows look the same.
    // `soft` is for masks that are more than the outline of a shape.
    int clip(const Row &row, Span &span, bool soft);

    // Calls use(part) for each part of the area that is damaged and visible.
    template <class Use> void each_part(const Area &area, const Use &use) const;
    void draw(const Shape &shape, const Area &area, const Paint &paint, bool soft = false);
    void draw_span(const Row &row, int rows, const Span &span, const Paint &paint);
    void draw_color(const Row &row, int rows, const Span &span, std::uint32_t color);
    void draw_source(const Row &row, int rows, const Span &span, const Paint &paint);
    // Draws a mask with one byte for each pixel of the area.
    void draw_mask(const Area &area, const std::uint8_t *mask, std::ptrdiff_t stride,
                   const Paint &paint);
    // Lets add(mask, stride, band) fill masks for one band of the area after the other.
    template <class Add> void draw_bands(const Area &area, const Paint &paint, const Add &add);
    void draw_pixels(const Pixels &pixels, const RoundedBox &box, const Paint &paint);
    // Draws a shape or a set of points with a fill that spans the given sides.
    template <class Draw> void with_paint(const Fill &fill, const Sides &sides, const Draw &draw);

    const Kernels &kernels_;
    std::vector<Area> damage_; // without overlaps
    State state_;
    std::vector<State> states_; // to go back to
    std::vector<RoundedBox> clips_;
    std::vector<Layer> layers_;
    std::size_t layers_open_ = 0, layers_used_ = 0;

    // Working memory, as wide as the picture.
    std::vector<std::uint8_t> mask_, clip_mask_;
    std::vector<std::uint32_t> colors_;
    Scratch scratch_;
    // Only used by some shapes.
    std::vector<std::uint8_t> band_;
    std::vector<std::uint32_t> area_;
    std::vector<Footprint> footprints_;
    std::vector<GradientPart> gradient_parts_;
};

} // namespace minnow::paint
