#pragma once

#include <cstdint>
#if defined(__SSE2__) && !defined(MINNOW_PORTABLE)
#include <immintrin.h>
#endif

// The formulas behind every shape. Raster and the GPU module both follow them,
// so they give the same picture. They work on a float or on a vector of floats.
//
// Conventions
//   Pixel x covers x to x + 1, and its center is at x + 0.5.
//   Coverage is the part of a pixel's area that a shape covers, 0 to 1.
//   Colors are premultiplied before anything is mixed, then rounded to 8 bits.
//   Blending is  target = source + target * (1 - source alpha).
//
// Rounded box (box, clip, image): overlap() in x times overlap() in y. A pixel
// whose center lies outside the center of a corner's ellipse, in both x and y,
// is also limited to ellipse(). Radii that do not fit are all made smaller by
// the same factor, as in CSS.
//
// Clip: the coverage of a box, border or image becomes the smaller one of itself
// and that of the clip, so that a box with the same edge as the clip keeps it.
// Everything else is multiplied with the coverage of the clip.
//
// Border: the outer box minus the inner one. An inner radius is the outer one
// less the width of the edge, separately in x and y, so corners between edges
// of different widths are elliptical.
//
// Linear gradient: t = 0.5 + (dx * sin(angle) - dy * cos(angle)) / length, with
// dx and dy measured from the center of the box and
// length = |width * sin(angle)| + |height * cos(angle)|.
// Radial: t = length(dx / (width * sqrt(1/2)), dy / (height * sqrt(1/2))).
// Conic: t = fract(turn(dx, dy) - angle / 360).
// Color: a stop placed before an earlier one moves to it. t picks the last stop
// at or before it, and premultiplied colors are mixed from there to the next.
//
// Shadow: without blur it is a box. Otherwise the standard deviation s is half the
// blur, but at least least_deviation, and with
// q(x, l, r) = normal((x - l) / s) - normal((x - r) / s):
//   the rows between the corners give  q(y, top, bottom) * q(x, left, right)
//   the rows of the corners, r high, are the sum over the ShadowNodes n of
//     n.weight * r / s * gaussian((y - top - r * n.depth) / s) * q(x, left + il, right - ir)
//   where il and ir are how far the rounded corners reach in at that depth.
// This stays within 0.3 / 255 of a true Gaussian. An outer shadow is multiplied
// with beside(coverage of the box), an inner one with the coverage of the box.
//
// Lines: pieces with round ends, of which the largest coverage counts. A piece is
// strip() with the distance to its nearest point. The two ends of the line are
// also limited to a rectangle, or thin ones would be too long. It goes beyond the
// line by half of its width, or as little as 0.785 times that if it is thin.
//
// Area under a graph: the exact area. It is added up in 1/65536 of a pixel.
//
// Ring segment: strip() with the distance to the middle of the ring, times what
// the two ends leave, which are half_plane()s b and e through the center:
// max(0, b + e - 1), or min(1, b + e) for more than half of a circle. Round ends
// are circles, and the largest coverage counts.
//
// Image: a pixel is the average of the part of the source that lies under it,
// but at least one source pixel wide and high. That is an area average when the
// image gets smaller and bilinear when it gets larger.
namespace minnow::paint::shade {

// Everything here is static, because the kernels are compiled several times for
// different processors and must not share compiled functions.

template <class F> static inline F smaller(F a, F b) {
    return a < b ? a : b;
}
template <class F> static inline F larger(F a, F b) {
    return a > b ? a : b;
}
template <class F> static inline F magnitude(F a) {
    return a < 0.0F ? -a : a;
}

template <class F> static inline F root(F value) {
    if constexpr (sizeof(F) == sizeof(float)) {
        return __builtin_sqrtf(value);
    } else {
#if defined(__AVX2__) && !defined(MINNOW_PORTABLE)
        if constexpr (sizeof(F) == 32) {
            return F(_mm256_sqrt_ps(__m256(value)));
        }
#endif
#if defined(__SSE2__) && !defined(MINNOW_PORTABLE)
        if constexpr (sizeof(F) == 16) {
            return F(_mm_sqrt_ps(__m128(value)));
        }
#endif
        for (unsigned i = 0; i < sizeof(F) / sizeof(float); i++) {
            value[i] = __builtin_sqrtf(value[i]);
        }
        return value;
    }
}

// How much of the pixel that starts at `pixel` lies between low and high.
template <class F> static inline F overlap(F low, F high, F pixel) {
    const F covered = smaller(high, pixel + 1.0F) - larger(low, pixel);
    return larger(covered, covered * 0.0F);
}

// How much of a pixel lies behind a straight edge. The distance goes from the
// edge to the center of the pixel, negative inside. (nx, ny) is the direction
// of the edge's normal, with length 1.
template <class F> static inline F half_plane(F distance, F nx, F ny) {
    const F a = magnitude(nx), b = magnitude(ny), away = magnitude(distance);
    const F wide = larger(larger(a, b), a * 0.0F + 1e-6F), narrow = smaller(a, b);
    // The edge cuts off a triangle, or it crosses two opposite sides.
    const F left = larger((wide + narrow) * 0.5F - away, away * 0.0F);
    const F triangle = left * left / larger(2.0F * wide * narrow, a * 0.0F + 1e-9F);
    const F outside = away <= (wide - narrow) * 0.5F ? 0.5F - away / wide : triangle;
    return distance < 0.0F ? 1.0F - outside : outside;
}

// Coverage of an ellipse around the origin with the radii 1 / ix and 1 / iy.
// The edge is treated as straight inside the pixel, moved by how much it bends.
template <class F> static inline F ellipse(F x, F y, F ix, F iy) {
    const F u = x * ix, v = y * iy;
    const F gx = u * ix, gy = v * iy;
    const F tiny = x * 0.0F + 1e-12F;
    const F level = larger(root(u * u + v * v), tiny);
    const F slope = larger(root(gx * gx + gy * gy), tiny);
    const F nx = gx / slope, ny = gy / slope;
    const F bend = slope / level;
    // The radius of the circle that fits the edge here.
    const F radius = larger(bend * bend * bend / (ix * ix * iy * iy), x * 0.0F + 0.5F);
    const F wide = larger(magnitude(nx), magnitude(ny));
    const F distance = level * (level - 1.0F) / slope;
    return half_plane(distance + 1.0F / (24.0F * radius * wide * wide), nx, ny);
}

// Coverage of a line of this width, given the distance to its middle.
template <class F> static inline F strip(F distance, F half_width, F nx, F ny) {
    return half_plane(distance - half_width, nx, ny) - half_plane(distance + half_width, nx, ny);
}

// The integral of gaussian() up to x.
template <class F> static inline F normal(F x) {
    const F z = magnitude(x) * 0.70710678F;
    F power = 1.0F + (0.278393F + (0.230389F + (0.000972F + 0.078108F * z) * z) * z) * z;
    power *= power;
    power *= power;
    const F tail = 0.5F / power;
    return x < 0.0F ? tail : 1.0F - tail;
}

template <class F> static inline F gaussian(F x) {
    return 0.39894228F * __builtin_expf(-0.5F * x * x);
}

// The angle of a direction, clockwise from the top, from 0 to 1.
template <class F> static inline F turn(F x, F y) {
    const F a = magnitude(x), b = magnitude(y);
    const F q = smaller(a, b) / larger(larger(a, b), x * 0.0F + 1e-12F), s = q * q;
    F angle = q * (0.15913362F +
                   s * (-0.05256880F + s * (0.02867030F + s * (-0.01354930F + s * 0.00331600F))));
    angle = a > b ? 0.25F - angle : angle;
    angle = y > 0.0F ? 0.5F - angle : angle;
    return x < 0.0F ? 1.0F - angle : angle;
}

// How strong an outer shadow is where the box covers part of a pixel. The box is
// drawn over it later. Fading the shadow out as fast as the box appears would
// leave a light line between them, so it assumes a box that is nearly opaque.
template <class F> static inline F beside(F coverage) {
    return (1.0F - coverage) / (1.0F - 0.9F * coverage);
}

// About as soft as the smoothed edge of a box.
inline constexpr float least_deviation = 0.3F;

// Where to sample the rows of a rounded corner, for shadows. The quarter circle
// is divided into equal angles, one for every two standard deviations of the
// radius, with four Gauss-Legendre points in each.
inline constexpr float gauss_point[4] = {-0.86113631F, -0.33998104F, 0.33998104F, 0.86113631F};
inline constexpr float gauss_weight[4] = {0.34785485F, 0.65214515F, 0.65214515F, 0.34785485F};

static inline int shadow_parts(float radius, float deviation) {
    return 1 + static_cast<int>(radius / (2.0F * deviation));
}

struct ShadowNode {
    float depth;  // below the top of the corner, as a part of the radius
    float weight; // times radius / deviation
};

static inline ShadowNode shadow_node(int index, int parts) {
    const float quarter = 1.57079633F;
    const float angle = (static_cast<float>(index / 4) + 0.5F + 0.5F * gauss_point[index % 4]) *
                        quarter / static_cast<float>(parts);
    return {1.0F - __builtin_cosf(angle), gauss_weight[index % 4] * 0.5F * quarter /
                                              static_cast<float>(parts) * __builtin_sinf(angle)};
}

} // namespace minnow::paint::shade
