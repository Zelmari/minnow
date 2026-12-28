#pragma once

#include "paint/canvas.hpp"
#include "paint/kernels.hpp"
#include "paint/shapes.hpp"

#include <span>
#include <vector>

// Lines, graphs and rings. They are turned into masks, one byte for each pixel,
// that say how much of it is covered. The GPU module uses the same masks.
namespace minnow::paint {

// Room for the mask of an area. Rows have at least `spare` more bytes than the
// area is wide.
struct Mask {
    std::uint8_t *data;
    std::ptrdiff_t stride;
    Area area;
};

class Curve {
  public:
    // Everything it may touch. Empty if there is nothing to draw.
    virtual Area pixels() const = 0;
    // Adds itself to a mask that is all 0. Every pixel gets the same value, no
    // matter which area it is part of.
    virtual void draw(const Kernels &kernels, const Mask &mask) = 0;

  protected:
    ~Curve() = default;
};

// See Canvas::line().
class Line final : public Curve {
  public:
    Line(std::span<const Point> points, float width);
    Area pixels() const override { return pixels_; }
    void draw(const Kernels &kernels, const Mask &mask) override;

  private:
    std::span<const Point> points_;
    float half_width_;
    Area pixels_;
};

// See Canvas::area_below().
class Graph final : public Curve {
  public:
    // `sums` is working memory that can be used again.
    Graph(std::span<const Point> points, float base, std::vector<std::uint32_t> &sums);
    Area pixels() const override { return sides_.pixels(); }
    void draw(const Kernels &kernels, const Mask &mask) override;
    // What a gradient spans.
    const Sides &sides() const { return sides_; }

  private:
    std::span<const Point> points_;
    float base_;
    std::vector<std::uint32_t> &sums_;
    Sides sides_;
};

// See Canvas::arc().
class Arc final : public Curve {
  public:
    Arc(Point center, float radius, float width, float from, float sweep, bool round_ends);
    Area pixels() const override { return pixels_; }
    void draw(const Kernels &kernels, const Mask &mask) override;

  private:
    Ring ring_{};
    Point ends_[2];
    bool round_ends_ = false;
    Area pixels_;
};

} // namespace minnow::paint
