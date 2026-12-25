#include "paint/kernels.hpp"

#include "paint/shade.hpp"

#include <cstring>

// Compiled several times with different processor flags and MINNOW_KERNELS set to
// the name of the version. Everything except the table must stay static, or a
// version for a newer processor could end up being used on an older one.
//
// MINNOW_PORTABLE leaves out all processor-specific code, to test on x86 what
// other processors run.

namespace minnow::paint {
namespace {

#ifdef __AVX2__
constexpr int widest = 8;
#else
constexpr int widest = 4;
#endif

template <int N> struct Vectors {
    typedef std::uint32_t Pixels __attribute__((vector_size(N * 4)));
    typedef std::uint16_t Halves __attribute__((vector_size(N * 4)));
    typedef std::int32_t Ints __attribute__((vector_size(N * 4)));
    typedef float Floats __attribute__((vector_size(N * 4)));
    typedef std::uint8_t Bytes __attribute__((vector_size(N)));
};
template <int N> using Pixels = typename Vectors<N>::Pixels;
template <int N> using Halves = typename Vectors<N>::Halves;
template <int N> using Ints = typename Vectors<N>::Ints;
template <int N> using Floats = typename Vectors<N>::Floats;
template <int N> using Bytes = typename Vectors<N>::Bytes;

template <class V> [[gnu::always_inline]] inline V load(const void *from) {
    V value;
    __builtin_memcpy(&value, from, sizeof(V));
    return value;
}

template <class V> [[gnu::always_inline]] inline void store(void *to, V value) {
    __builtin_memcpy(to, &value, sizeof(V));
}

// Between bytes and integers from 0 to 255. GCC does this one by one for SSE2.
template <int N> [[gnu::always_inline]] inline Ints<N> widen(Bytes<N> bytes) {
#if defined(__SSE2__) && !defined(MINNOW_PORTABLE)
    if constexpr (N == 4) {
        const __m128i zero = _mm_setzero_si128();
        const __m128i halves = _mm_unpacklo_epi8(_mm_cvtsi32_si128(int(bytes)), zero);
        return Ints<N>(_mm_unpacklo_epi16(halves, zero));
    }
#endif
    return __builtin_convertvector(bytes, Ints<N>);
}

template <int N> [[gnu::always_inline]] inline Bytes<N> narrow(Ints<N> values) {
#if defined(__SSE2__) && !defined(MINNOW_PORTABLE)
    if constexpr (N == 4) {
        const __m128i halves = _mm_packs_epi32(__m128i(values), __m128i(values));
        return Bytes<N>(_mm_cvtsi128_si32(_mm_packus_epi16(halves, halves)));
    }
#endif
    return __builtin_convertvector(values, Bytes<N>);
}

// (a * b) >> 16 for each half.
template <int N> [[gnu::always_inline]] inline Halves<N> multiply_high(Halves<N> a, Halves<N> b) {
#if defined(__AVX2__) && !defined(MINNOW_PORTABLE)
    if constexpr (N == 8) {
        return Halves<N>(_mm256_mulhi_epu16(__m256i(a), __m256i(b)));
    }
#endif
#if defined(__SSE2__) && !defined(MINNOW_PORTABLE)
    if constexpr (N == 4) {
        return Halves<N>(_mm_mulhi_epu16(__m128i(a), __m128i(b)));
    }
#endif
    const Pixels<N> wide_a = Pixels<N>(a), wide_b = Pixels<N>(b);
    const Pixels<N> low = ((wide_a & 0xffff) * (wide_b & 0xffff)) >> 16;
    const Pixels<N> high = ((wide_a >> 16) * (wide_b >> 16)) & 0xffff0000;
    return Halves<N>(low | high);
}

template <int N> [[gnu::always_inline]] inline Halves<N> all_halves(unsigned value) {
    return Halves<N>(Pixels<N>{} + (value | value << 16));
}

// a * b / 255, rounded, for values up to 255.
template <int N> [[gnu::always_inline]] inline Halves<N> scale(Halves<N> a, Halves<N> b) {
    return multiply_high<N>(Halves<N>(a * b + 128), all_halves<N>(257));
}

// source + target * (1 - source alpha). The source comes as its even and odd bytes.
template <int N>
[[gnu::always_inline]] inline Pixels<N> over(Halves<N> even, Halves<N> odd, Pixels<N> target) {
    const Pixels<N> rest = 255 - (Pixels<N>(odd) >> 16);
    const Halves<N> keep = Halves<N>(rest | rest << 16);
    even += scale<N>(Halves<N>(target & 0x00ff00ff), keep);
    odd += scale<N>(Halves<N>(target) >> 8, keep);
    return Pixels<N>(even) | Pixels<N>(odd) << 8;
}

template <int N> [[gnu::always_inline]] inline Halves<N> mask_halves(const std::uint8_t *mask) {
    const auto wide = Pixels<N>(widen<N>(load<Bytes<N>>(mask)));
    return Halves<N>(wide | wide << 16);
}

// Runs step(i, target) for whole vectors. The last one may overlap the one before.
// It is loaded first, so that every pixel is changed only once.
template <int N, class Step>
[[gnu::always_inline]] inline void each_vector(std::uint32_t *to, int width, const Step &step) {
    if (width >= N) {
        const int last = width - N;
        const auto end = load<Pixels<N>>(to + last);
        for (int i = 0; i < last; i += N) {
            store(to + i, step.template operator()<N>(i, load<Pixels<N>>(to + i)));
        }
        store(to + last, step.template operator()<N>(last, end));
    } else if constexpr (N > 1) {
        each_vector<N == 4 ? 1 : N / 2>(to, width, step);
    }
}

void fill(std::uint32_t *to, std::ptrdiff_t stride, int width, int height, std::uint32_t color) {
    for (; height > 0; height--, to += stride) {
        each_vector<widest>(to, width, [&]<int N>(int, Pixels<N>) { return Pixels<N>{} + color; });
    }
}

void blend_color(std::uint32_t *to, std::ptrdiff_t stride, int width, int height,
                 std::uint32_t color) {
    const unsigned rest = 255 - (color >> 24);
    if (rest == 255) {
        return;
    }
    // target * rest / 255 with 8 more bits, so that one multiplication is enough. This rounds
    // exactly like scale() for all values.
    const unsigned factor = rest * 257 + (rest >> 7);
    const std::uint32_t even_color = ((color & 0x00ff00ff) << 8) + 0x00800080;
    const std::uint32_t odd_color = (color & 0xff00ff00) + 0x00800080;
    for (; height > 0; height--, to += stride) {
        each_vector<widest>(to, width, [&]<int N>(int, Pixels<N> target) {
            const Halves<N> factors = all_halves<N>(factor);
            const Halves<N> even = multiply_high<N>(Halves<N>(target) << 8, factors) +
                                   Halves<N>(Pixels<N>{} + even_color);
            const Halves<N> odd = multiply_high<N>(Halves<N>(target & 0xff00ff00), factors) +
                                  Halves<N>(Pixels<N>{} + odd_color);
            return Pixels<N>(Pixels<N>(even >> 8) | (Pixels<N>(odd) & 0xff00ff00));
        });
    }
}

void blend_mask(std::uint32_t *to, std::ptrdiff_t stride, const std::uint8_t *mask,
                std::ptrdiff_t mask_stride, int width, int height, std::uint32_t color) {
    for (; height > 0; height--, to += stride, mask += mask_stride) {
        each_vector<widest>(to, width, [&]<int N>(int i, Pixels<N> target) {
            const Halves<N> cover = mask_halves<N>(mask + i);
            const Halves<N> even = scale<N>(Halves<N>(Pixels<N>{} + (color & 0x00ff00ff)), cover);
            const Halves<N> odd =
                scale<N>(Halves<N>(Pixels<N>{} + (color >> 8 & 0x00ff00ff)), cover);
            return over<N>(even, odd, target);
        });
    }
}

void blend_pixels(std::uint32_t *to, std::ptrdiff_t stride, const std::uint32_t *from,
                  std::ptrdiff_t from_stride, int width, int height) {
    for (; height > 0; height--, to += stride, from += from_stride) {
        each_vector<widest>(to, width, [&]<int N>(int i, Pixels<N> target) {
            const auto source = load<Pixels<N>>(from + i);
            return over<N>(Halves<N>(source & 0x00ff00ff), Halves<N>(source) >> 8, target);
        });
    }
}

void blend_masked_pixels(std::uint32_t *to, const std::uint32_t *from, const std::uint8_t *mask,
                         int width) {
    each_vector<widest>(to, width, [&]<int N>(int i, Pixels<N> target) {
        const auto source = load<Pixels<N>>(from + i);
        const Halves<N> cover = mask_halves<N>(mask + i);
        return over<N>(scale<N>(Halves<N>(source & 0x00ff00ff), cover),
                       scale<N>(Halves<N>(source) >> 8, cover), target);
    });
}

void multiply(std::uint8_t *mask, const std::uint8_t *other, int width) {
    for (int i = 0; i < width; i++) {
        const unsigned product = mask[i] * other[i] + 128U;
        mask[i] = static_cast<std::uint8_t>((product + (product >> 8)) >> 8);
    }
}

void limit(std::uint8_t *mask, const std::uint8_t *other, int width) {
    for (int i = 0; i < width; i++) {
        mask[i] = mask[i] < other[i] ? mask[i] : other[i];
    }
}

void subtract(std::uint8_t *mask, const std::uint8_t *other, int width) {
    for (int i = 0; i < width; i++) {
        mask[i] = static_cast<std::uint8_t>(mask[i] > other[i] ? mask[i] - other[i] : 0);
    }
}

using F = Floats<widest>;

// The centers of the pixels from x on.
[[gnu::always_inline]] inline F centers(int x) {
    static constexpr float steps[8] = {0.5F, 1.5F, 2.5F, 3.5F, 4.5F, 5.5F, 6.5F, 7.5F};
    return static_cast<float>(x) + load<F>(steps);
}

[[gnu::always_inline]] inline F limited(F value) {
    return shade::smaller(shade::larger(value, F{}), F{} + 1.0F);
}

[[gnu::always_inline]] inline Bytes<widest> to_bytes(F coverage) {
    return narrow<widest>(__builtin_convertvector(coverage * 255.0F + 0.5F, Ints<widest>));
}

[[gnu::always_inline]] inline void keep_larger(std::uint8_t *mask, F coverage) {
    const auto old = load<Bytes<widest>>(mask), now = to_bytes(limited(coverage));
    store(mask, Bytes<widest>(old > now ? old : now));
}

void corner(std::uint8_t *mask, int x, int width, const CornerRow &row) {
    const F zero{};
    for (int i = 0; i < width; i += widest) {
        const F center = centers(x + i);
        const F box = shade::overlap(zero + row.x0, zero + row.x1, center - 0.5F) * row.height;
        const F away = (center - row.center) * row.side;
        const F round = shade::ellipse(away, zero + row.y, zero + row.ix, zero + row.iy);
        // Beside the corner, only the straight sides count.
        store(mask + i, to_bytes(away > 0.0F ? shade::smaller(box, round) : box));
    }
}

void add_segment(std::uint8_t *mask, int x, int y, int width, const Segment &segment) {
    const F zero{};
    const F from_y = zero + (static_cast<float>(y) + 0.5F - segment.y);
    for (int i = 0; i < width; i += widest) {
        const F from_x = centers(x + i) - segment.x;
        const F along = limited((from_x * segment.dx + from_y * segment.dy) * segment.inverse);
        const F away_x = from_x - along * segment.dx, away_y = from_y - along * segment.dy;
        const F distance = shade::root(away_x * away_x + away_y * away_y);
        // Right on the line there is no direction to it.
        const Ints<widest> near = distance < 1e-3F;
        const F safe = near ? zero + 1.0F : distance;
        const F nx = near ? zero - segment.along_y : away_x / safe;
        const F ny = near ? zero + segment.along_x : away_y / safe;
        F coverage = shade::strip(distance, zero + segment.half_width, nx, ny);
        if (segment.limited) {
            // That takes the line to go on through the whole pixel, so cut it at its ends.
            const F place = from_x * segment.along_x + from_y * segment.along_y;
            const F along_x = zero + segment.along_x, along_y = zero + segment.along_y;
            const F cut = shade::half_plane(segment.first - place, along_x, along_y) +
                          shade::half_plane(place - segment.last, along_x, along_y) - 1.0F;
            const F across = from_y * segment.along_x - from_x * segment.along_y;
            const F straight = shade::strip(across, zero + segment.half_width, -along_y, along_x);
            coverage = shade::smaller(coverage, straight * cut);
        }
        keep_larger(mask + i, coverage);
    }
}

void add_ring(std::uint8_t *mask, int x, int y, int width, const Ring &ring) {
    const F zero{};
    const F away_y = zero + (static_cast<float>(y) + 0.5F - ring.y);
    for (int i = 0; i < width; i += widest) {
        const F away_x = centers(x + i) - ring.x;
        const F distance =
            shade::larger(shade::root(away_x * away_x + away_y * away_y), zero + 1e-6F);
        F coverage = shade::strip(distance - ring.radius, zero + ring.half_width, away_x / distance,
                                  away_y / distance);
        if (!ring.full) {
            const F begin = shade::half_plane(away_x * ring.begin_x + away_y * ring.begin_y,
                                              zero + ring.begin_x, zero + ring.begin_y);
            const F end = shade::half_plane(away_x * ring.end_x + away_y * ring.end_y,
                                            zero + ring.end_x, zero + ring.end_y);
            coverage *= limited(ring.large ? begin + end : begin + end - 1.0F);
        }
        keep_larger(mask + i, coverage);
    }
}

void blurred_edge(float *to, int x, int width, float edge, float scale) {
    for (int i = 0; i < width; i += widest) {
        store(to + i, shade::normal((centers(x + i) - edge) * scale));
    }
}

void add_row(float *sums, const float *row, int width, float weight) {
    for (int i = 0; i < width; i += widest) {
        store(sums + i, F(load<F>(sums + i) + weight * load<F>(row + i)));
    }
}

void finish_mask(std::uint8_t *mask, const float *sums, int width, float offset) {
    for (int i = 0; i < width; i += widest) {
        store(mask + i, to_bytes(limited(load<F>(sums + i) + offset)));
    }
}

[[gnu::always_inline]] inline bool all(Ints<widest> condition) {
#if defined(__AVX2__) && !defined(MINNOW_PORTABLE)
    return _mm256_movemask_ps(__m256(condition)) == 0xff;
#elif defined(__SSE2__) && !defined(MINNOW_PORTABLE)
    return _mm_movemask_ps(__m128(condition)) == 0xf;
#else
    int result = -1;
    for (int i = 0; i < widest; i++) {
        result &= condition[i];
    }
    return result != 0;
#endif
}

template <class V> [[gnu::always_inline]] inline V mix(V t, float from, float to) {
    return (1.0F - t) * from + t * to;
}

std::uint32_t gradient_color(const Gradient &gradient, float t) {
    const GradientPart *part = gradient.parts;
    while (part + 1 < gradient.parts + gradient.count && t >= part->end) {
        part++;
    }
    const float along = part->scale == 0.0F ? 0.0F : (t - part->begin) * part->scale;
    const auto channel = [&](int number) {
        return static_cast<std::uint32_t>(mix(along, part->from[number], part->to[number]) + 0.5F);
    };
    return channel(3) << 24 | channel(0) << 16 | channel(1) << 8 | channel(2);
}

template <Gradient::Kind kind>
[[gnu::always_inline]] inline void gradient_row(std::uint32_t *to, int x, int y, int width,
                                                const Gradient &gradient) {
    using P = Pixels<widest>;
    const F zero{};
    const float middle = static_cast<float>(y) + 0.5F - gradient.y;
    const GradientPart *part = gradient.parts;
    const GradientPart *last = gradient.parts + gradient.count - 1;
    for (int i = 0; i < width; i += widest) {
        const F away = centers(x + i) - gradient.x;
        F t;
        if constexpr (kind == Gradient::Kind::linear) {
            t = 0.5F + (away * gradient.scale_x + middle * gradient.scale_y);
        } else if constexpr (kind == Gradient::Kind::radial) {
            const F across = away * gradient.scale_x;
            const float down = middle * gradient.scale_y;
            t = shade::root(across * across + down * down);
        } else {
            t = shade::turn(away, zero + middle) - gradient.start;
            t = t < 0.0F ? t + 1.0F : t;
        }
        if (!all((t >= part->begin) & (t < part->end))) {
            for (part = gradient.parts; part < last && t[0] >= part->end;) {
                part++;
            }
            if (!all((t >= part->begin) & (t < part->end))) {
                P colors{};
                for (int lane = 0; lane < widest; lane++) {
                    colors[lane] = gradient_color(gradient, t[lane]);
                }
                store(to + i, colors);
                continue;
            }
        }
        const F along = part->scale == 0.0F ? zero : (t - part->begin) * part->scale;
        const auto channel = [&](int number) {
            return P(__builtin_convertvector(
                mix(along, part->from[number], part->to[number]) + 0.5F, Ints<widest>));
        };
        store(to + i, P(channel(3) << 24 | channel(0) << 16 | channel(1) << 8 | channel(2)));
    }
}

void gradient(std::uint32_t *to, int x, int y, int width, const Gradient &gradient) {
    switch (gradient.kind) {
    case Gradient::Kind::linear:
        return gradient_row<Gradient::Kind::linear>(to, x, y, width, gradient);
    case Gradient::Kind::radial:
        return gradient_row<Gradient::Kind::radial>(to, x, y, width, gradient);
    case Gradient::Kind::conic:
        return gradient_row<Gradient::Kind::conic>(to, x, y, width, gradient);
    }
}

using Channels = Floats<4>;

// The four channels of one or two pixels.
template <int N> [[gnu::always_inline]] inline Floats<N> channels(const std::uint32_t *pixels) {
    return __builtin_convertvector(widen<N>(load<Bytes<N>>(pixels)), Floats<N>);
}

void add_pixels(float *sums, const std::uint32_t *row, int width, float weight) {
    int i = 0;
    for (; i + widest / 4 <= width; i += widest / 4, sums += widest) {
        store(sums, F(load<F>(sums) + weight * channels<widest>(row + i)));
    }
    for (; i < width; i++, sums += 4) {
        store(sums, Channels(load<Channels>(sums) + weight * channels<4>(row + i)));
    }
}

void finish_pixels(std::uint32_t *to, const float *sums, int first, const Footprint *footprints,
                   int width) {
    for (int i = 0; i < width; i++) {
        const Footprint &footprint = footprints[i];
        const float *from = sums + std::ptrdiff_t{4} * (footprint.first - first);
        const float *last = sums + std::ptrdiff_t{4} * (footprint.last - first);
        Channels sum = load<Channels>(from) * footprint.first_weight;
        if (from < last) {
            if (from + 4 < last) {
                Channels middle{};
                for (from += 4; from < last; from += 4) {
                    middle += load<Channels>(from);
                }
                sum += middle * footprint.weight;
            }
            sum += load<Channels>(last) * footprint.last_weight;
        }
        store(to + i, narrow<4>(__builtin_convertvector(sum + 0.5F, Ints<4>)));
    }
}

} // namespace

#define MINNOW_JOIN(a, b) a##b
#define MINNOW_TABLE(name) MINNOW_JOIN(kernels_, name)
#define MINNOW_TEXT(name) #name
#define MINNOW_NAME(name) MINNOW_TEXT(name)

const Kernels &MINNOW_TABLE(MINNOW_KERNELS)() {
    static constexpr Kernels table = {
        .name = MINNOW_NAME(MINNOW_KERNELS),
        .fill = fill,
        .blend_color = blend_color,
        .blend_mask = blend_mask,
        .blend_pixels = blend_pixels,
        .blend_masked_pixels = blend_masked_pixels,
        .multiply = multiply,
        .limit = limit,
        .subtract = subtract,
        .add_segment = add_segment,
        .add_ring = add_ring,
        .corner = corner,
        .blurred_edge = blurred_edge,
        .add_row = add_row,
        .finish_mask = finish_mask,
        .gradient = gradient,
        .add_pixels = add_pixels,
        .finish_pixels = finish_pixels,
    };
    return table;
}

} // namespace minnow::paint
