#pragma once

#include <cstddef>
#include <cstdint>

// The inner loops of Raster. kernels.cpp is compiled once for every kind of
// processor worth having its own version. All versions give identical pixels.
//
// Blocks of pixels are premultiplied ARGB, with strides counted in elements. A
// stride of 0 uses the same row again and again. Buffers for masks and sums need
// room for `spare` more elements than asked for.
namespace minnow::paint {

inline constexpr int spare = 8;

// One corner of a rounded box in one row of pixels.
struct CornerRow {
    float x0, x1; // sides of the box
    float height; // how much of the row the box covers
    float center; // x of the ellipse
    float y;      // from its center to the middle of the row
    float side;   // 1 for corners on the right, -1 on the left
    float ix, iy; // 1 / radius
};

// The part of a gradient between two stops. Colors are premultiplied, 0 to 255,
// as red, green, blue, alpha.
struct GradientPart {
    float begin, end;
    float scale; // 1 / (end - begin), or 0 for a single color
    float from[4], to[4];
};

struct Gradient {
    enum class Kind : std::uint8_t { linear, radial, conic };
    Kind kind = Kind::linear;
    float x = 0, y = 0;             // the center
    float scale_x = 0, scale_y = 0; // by how much t changes for each pixel
    float start = 0;                // where a conic gradient begins, 0 to 1
    // In order. The first begins at minus infinity, the last ends at infinity.
    const GradientPart *parts = nullptr;
    int count = 0;
};

// A piece of a line. Its ends are round.
struct Segment {
    float x, y;             // where it begins
    float dx, dy;           // to its end
    float inverse;          // 1 / length^2, or 0 if it is just a point
    float along_x, along_y; // its direction
    float half_width;
    // Nothing is drawn before and after these distances from the beginning.
    float first, last;
    bool limited; // or not, for pieces that go on in others at both ends
};

// Part of a ring. A direction (x, y) is inside the first edge when
// x * edge_x + y * edge_y < 0.
struct Ring {
    float x, y;
    float radius, half_width;
    float begin_x, begin_y, end_x, end_y;
    bool full;
    bool large; // more than half of the circle
};

// Which pixels of an image row end up in one pixel, and how much of each.
struct Footprint {
    int first, last;
    float first_weight, weight, last_weight;
};

struct Kernels {
    const char *name;

    void (*fill)(std::uint32_t *to, std::ptrdiff_t stride, int width, int height,
                 std::uint32_t color);
    void (*blend_color)(std::uint32_t *to, std::ptrdiff_t stride, int width, int height,
                        std::uint32_t color);
    void (*blend_mask)(std::uint32_t *to, std::ptrdiff_t stride, const std::uint8_t *mask,
                       std::ptrdiff_t mask_stride, int width, int height, std::uint32_t color);
    void (*blend_pixels)(std::uint32_t *to, std::ptrdiff_t stride, const std::uint32_t *from,
                         std::ptrdiff_t from_stride, int width, int height);
    void (*blend_masked_pixels)(std::uint32_t *to, const std::uint32_t *from,
                                const std::uint8_t *mask, int width);

    // mask = mask * other, the smaller of both, mask - other
    void (*multiply)(std::uint8_t *mask, const std::uint8_t *other, int width);
    void (*limit)(std::uint8_t *mask, const std::uint8_t *other, int width);
    void (*subtract)(std::uint8_t *mask, const std::uint8_t *other, int width);
    // mask = larger of mask and the shape
    void (*add_segment)(std::uint8_t *mask, int x, int y, int width, const Segment &segment);
    void (*add_ring)(std::uint8_t *mask, int x, int y, int width, const Ring &ring);

    void (*corner)(std::uint8_t *mask, int x, int width, const CornerRow &corner);
    // to = normal((pixel center - edge) * scale)
    void (*blurred_edge)(float *to, int x, int width, float edge, float scale);
    // sums += weight * row
    void (*add_row)(float *sums, const float *row, int width, float weight);
    // mask = sums + offset, limited to 0 to 1
    void (*finish_mask)(std::uint8_t *mask, const float *sums, int width, float offset);

    void (*gradient)(std::uint32_t *to, int x, int y, int width, const Gradient &gradient);
    // sums += weight * row, with four floats for each pixel
    void (*add_pixels)(float *sums, const std::uint32_t *row, int width, float weight);
    // Sums start at the pixel `first` of the image.
    void (*finish_pixels)(std::uint32_t *to, const float *sums, int first,
                          const Footprint *footprints, int width);
};

// For any processor the compiler supports. On x86-64 it uses SSE2.
const Kernels &kernels_baseline();
#ifdef __x86_64__
const Kernels &kernels_avx2();
#endif
// What other processors run, for any processor. Only linked by tests.
const Kernels &kernels_portable();
// The fastest ones this computer can run.
const Kernels &best_kernels();

} // namespace minnow::paint
