#pragma once

#include <array>
#include <cmath>
#include <cstdint>
#include <span>

// Drawing, without saying how. Raster draws on the CPU, the GPU module with
// OpenGL ES. Both must give the same picture.
//
// All positions and sizes are in real pixels with y pointing down. Rectangles
// may lie between pixels; their edges are then smoothed. Shapes that are empty or
// not a number draw nothing. The formulas for both are in shade.hpp.
namespace minnow::paint {

struct Point {
    float x = 0, y = 0;
};

struct Rect {
    float x = 0, y = 0, width = 0, height = 0;
    bool operator==(const Rect &) const = default;
};

// Whole pixels, for damage and buffers.
struct Area {
    int x = 0, y = 0, width = 0, height = 0;
    bool operator==(const Area &) const = default;
};

// Straight (not premultiplied) sRGB.
struct Color {
    std::uint8_t red = 0, green = 0, blue = 0, alpha = 255;
    bool operator==(const Color &) const = default;
};

struct Corners {
    float top_left = 0, top_right = 0, bottom_right = 0, bottom_left = 0;
    bool operator==(const Corners &) const = default;
};

struct Edges {
    float top = 0, right = 0, bottom = 0, left = 0;
    bool operator==(const Edges &) const = default;
};

struct Stop {
    float position = 0; // 0 to 1
    Color color;
};

// How an area is filled. Gradients follow CSS: 0 degrees points up, 90 right,
// radial ones reach the corners, and colors mix premultiplied.
struct Fill {
    enum class Kind : std::uint8_t { none, solid, linear, radial, conic };
    Kind kind = Kind::none;
    Color color{};
    float angle = 0;
    std::span<const Stop> stops{};
};

struct Shadow {
    float x = 0, y = 0;
    float blur = 0; // as in CSS, twice the standard deviation
    float spread = 0;
    Color color;
    bool inside = false;
};

struct Border {
    Edges width;
    Color color;
};

// Pixels of one glyph. Coverage has one byte for each pixel, color glyphs such
// as emoji have premultiplied ARGB.
struct GlyphImage {
    const std::uint8_t *data = nullptr;
    int width = 0, height = 0;
    int stride = 0; // bytes
    bool colored = false;
    // Stays the same as long as the pixels do, so a GPU can keep a copy.
    std::uint64_t id = 0;
};

struct PlacedGlyph {
    const GlyphImage *image;
    int x, y; // of the top left pixel
};

// Premultiplied ARGB, 32 bits for each pixel.
struct Image {
    const std::uint32_t *pixels = nullptr;
    int width = 0, height = 0;
    int stride = 0; // pixels
    std::uint64_t id = 0;
};

class Canvas {
  public:
    virtual ~Canvas() = default;

    // Everything until the matching pop() is limited to this shape. Clips nest.
    virtual void push_clip(const Rect &rect, const Corners &corners) = 0;
    // Everything until the matching pop() is drawn together, then faded.
    virtual void push_opacity(const Rect &bounds, float opacity) = 0;
    virtual void pop() = 0;
    // What is drawn outside of this has no effect, so that long texts and lists can
    // leave it out. It is everything unless the canvas knows better.
    virtual Area visible() const { return {-(1 << 29), -(1 << 29), 1 << 30, 1 << 30}; }

    // Replaces pixels instead of blending over them. For clearing.
    virtual void clear(const Area &area, Color color) = 0;
    virtual void box(const Rect &rect, const Corners &corners, const Fill &fill) = 0;
    virtual void border(const Rect &rect, const Corners &corners, const Border &border) = 0;
    virtual void shadow(const Rect &rect, const Corners &corners, const Shadow &shadow) = 0;
    // Colored glyphs keep their colors and only take the alpha.
    virtual void glyphs(std::span<const PlacedGlyph> glyphs, Color color) = 0;
    // Scaled to fill rect. A tint replaces the color and keeps the alpha, for
    // single-color icons.
    virtual void image(const Image &image, const Rect &rect, const Corners &corners, float opacity,
                       const Color *tint) = 0;
    // An open line through the points, for graphs. Joints and ends are round.
    virtual void line(std::span<const Point> points, float width, Color color) = 0;
    // The area between the points and the line y = base. A gradient spans the
    // smallest rectangle around both.
    virtual void area_below(std::span<const Point> points, float base, const Fill &fill) = 0;
    // A ring segment, for round progress. Angles in degrees, clockwise from the
    // top. A negative sweep goes the other way, 360 and more is the whole ring.
    // The radius is measured to the middle of the ring.
    virtual void arc(Point center, float radius, float width, float from, float sweep,
                     bool round_ends, Color color) = 0;
};

// Blur needs the GPU. This says what it depends on, so that everybody can tell
// what has to be drawn again. The largest deviation: more looks the same.
inline constexpr float most_blur = 1000;
// How far a blurred pixel looks around.
inline int blur_reach(float deviation) noexcept {
    return static_cast<int>(std::ceil(4 * std::fmin(std::fmax(deviation, 0.0F), most_blur))) + 4;
}

} // namespace minnow::paint
