#pragma once

#include "paint/canvas.hpp"
#include "paint/kernels.hpp"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <vector>

// The shapes Raster draws, one row of pixels at a time.
namespace minnow::paint {

// Numbers from outside may be anything. Everything beyond this is off screen.
inline constexpr float far_away = 1 << 20;

// Not a number becomes 0.
inline float tame(float value, float low, float high) {
    return value >= low ? std::min(value, high) : value < low ? low : std::clamp(0.0F, low, high);
}

inline int round_down(float value) {
    return static_cast<int>(std::floor(value));
}
inline int round_up(float value) {
    return static_cast<int>(std::ceil(value));
}

inline Area intersection(const Area &a, const Area &b) {
    const int x = std::max(a.x, b.x), y = std::max(a.y, b.y);
    return {x, y, std::max(0, std::min(a.x + a.width, b.x + b.width) - x),
            std::max(0, std::min(a.y + a.height, b.y + b.height) - y)};
}
inline bool is_empty(const Area &area) {
    return area.width <= 0 || area.height <= 0;
}

// The sides of a rectangle, with x0 <= x1 and y0 <= y1.
struct Sides {
    float x0 = 0, y0 = 0, x1 = 0, y1 = 0;
    bool empty() const { return !(x1 > x0 && y1 > y0); }
    Area pixels() const;
};
Sides sides_of(const Rect &rect);

// What a shape covers of one row. Between even_begin and even_end every pixel is
// covered by the same level, 0 to 255. Outside of that, but between begin and
// end, a mask has the coverage of each pixel.
struct Span {
    int begin = 0, end = 0;
    int even_begin = 0, even_end = 0;
    int level = 0;
    bool empty() const { return begin >= end; }
};

// Masks start at the left side of the area that is drawn.
struct Row {
    int y;
    int left, right;
};

class Shape {
  public:
    virtual Span row(const Kernels &kernels, const Row &row, std::uint8_t *mask) const = 0;
    // How many rows from y on, itself included, are certain to look like y.
    virtual int alike(int y) const = 0;

  protected:
    ~Shape() = default;
};

// Radii for the corners in the order of Corners. They may differ in x and y.
struct Radii {
    float x[4] = {}, y[4] = {};
};
// Follows CSS: radii that do not fit are all scaled down by the same factor.
Radii radii_of(const Sides &sides, const Corners &corners);

class RoundedBox final : public Shape {
  public:
    RoundedBox() = default;
    RoundedBox(const Sides &sides, const Radii &radii);

    Span row(const Kernels &kernels, const Row &row, std::uint8_t *mask) const override;
    int alike(int y) const override;
    // Whether every pixel of the area is covered completely.
    bool covers(const Area &area) const;

    Sides sides;
    Radii radii;

  private:
    // Rows without rounded corners that are fully inside.
    int straight_begin_ = 0, straight_end_ = 0;
};

// The inner outline of a border. Empty if nothing is left inside of it.
RoundedBox inside_of(const RoundedBox &box, const Edges &width);

// The box that casts a shadow, which is the element itself moved and resized.
RoundedBox caster_of(const RoundedBox &box, const Shadow &shadow);
// The standard deviation of a shadow, 0 if it has sharp edges.
float deviation_of(const Shadow &shadow);
// Everything the shadow of a box may touch.
Area shadow_area(const RoundedBox &box, const RoundedBox &caster, float deviation, bool inside);

// A row through a shadow, see shade.hpp. The first one stands for all rows
// between the rounded corners.
struct ShadowSample {
    float y, weight;
    float left, right; // where the box begins and ends in this row
    float now;         // how much it counts in the row that is drawn
};

// What shapes need room for besides the mask they fill. The first two are as
// wide as the picture.
struct Scratch {
    std::vector<std::uint8_t> mask;
    std::vector<float> sums;
    std::vector<ShadowSample> samples; // of the whole shadow
    std::vector<int> nearby;           // the ones that matter for one row
    std::vector<float> edges;          // see ShadowShape::edge()
};

class BorderShape final : public Shape {
  public:
    BorderShape(const RoundedBox &box, const Edges &width, Scratch &scratch);
    Span row(const Kernels &kernels, const Row &row, std::uint8_t *mask) const override;
    int alike(int y) const override;

  private:
    RoundedBox outer_, inner_;
    Scratch &scratch_;
};

class ShadowShape final : public Shape {
  public:
    // The box is the element that has the shadow.
    ShadowShape(const RoundedBox &box, const Shadow &shadow, Scratch &scratch);
    Span row(const Kernels &kernels, const Row &row, std::uint8_t *mask) const override;
    int alike(int y) const override;
    Area pixels() const;

  private:
    struct Side {
        int begin, end; // the pixels it is blurred over, in all rows
    };

    void add_corners(float outermost, float radius, bool below);
    // Finds the samples that matter for a row and adds up their weights.
    float find_nearby(int y) const;
    // How the left or right side of a sample fades out, from the pixel x on. Every row
    // needs this again, so it is kept for the part of the picture that is drawn.
    const float *edge(const Kernels &kernels, const Row &row, int sample, bool right, int x) const;
    // The shadow without the hole for the box. For an inner shadow, the light in it.
    Span blurred(const Kernels &kernels, const Row &row, int begin, int end, std::uint8_t *mask,
                 float strength) const;

    RoundedBox box_, caster_;
    bool inside_;
    bool sharp_;
    float deviation_ = 0;
    float middle_top_ = 0, middle_bottom_ = 0;
    Side left_{}, right_{};
    // For which part of the picture the edges have been worked out.
    mutable int edges_begin_ = 0, edges_end_ = -1;
    Scratch &scratch_;
};

// Limits the first span to the second one. How to combine the levels of a pixel
// is up to `mix`, either kernels.multiply or kernels.limit.
void restrict_to(const Row &row, Span &span, std::uint8_t *mask, const Span &other,
                 std::uint8_t *other_mask, void (*mix)(std::uint8_t *, const std::uint8_t *, int));

} // namespace minnow::paint
