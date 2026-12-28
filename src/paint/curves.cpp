#include "paint/curves.hpp"

#include <algorithm>
#include <cmath>
#include <limits>
#include <numbers>

namespace minnow::paint {
namespace {

bool usable(Point point) {
    return !std::isnan(point.x) && !std::isnan(point.y);
}

Point tamed(Point point) {
    return {tame(point.x, -far_away, far_away), tame(point.y, -far_away, far_away)};
}

// Calls use(from, to) for the pieces of a line. A single point is a piece as well.
template <class Use> void each_piece(std::span<const Point> points, const Use &use) {
    bool any = false, drawn = false;
    Point last;
    for (const Point &point : points) {
        if (!usable(point)) {
            continue;
        }
        const Point now = tamed(point);
        if (any) {
            use(last, now);
            drawn = true;
        }
        last = now;
        any = true;
    }
    if (any && !drawn) {
        use(last, last);
    }
}

std::size_t count_usable(std::span<const Point> points) {
    return static_cast<std::size_t>(std::count_if(points.begin(), points.end(), usable));
}

// The smallest sides around the points.
Sides sides_of(std::span<const Point> points) {
    constexpr float infinity = std::numeric_limits<float>::infinity();
    Sides sides{infinity, infinity, -infinity, -infinity};
    each_piece(points, [&](Point from, Point to) {
        sides.x0 = std::min({sides.x0, from.x, to.x});
        sides.y0 = std::min({sides.y0, from.y, to.y});
        sides.x1 = std::max({sides.x1, from.x, to.x});
        sides.y1 = std::max({sides.y1, from.y, to.y});
    });
    return sides;
}

// The first and last piece of a line end there, the others go on.
Segment make_segment(Point from, Point to, float half_width, bool first = true, bool last = true) {
    const float dx = to.x - from.x, dy = to.y - from.y;
    const float length = std::sqrt(dx * dx + dy * dy);
    Segment segment{from.x, from.y, 0, 0, 0, 1, 0, half_width, 0, 0, first || last};
    if (length > 0) {
        segment.dx = dx;
        segment.dy = dy;
        segment.inverse = 1 / (length * length);
        segment.along_x = dx / length;
        segment.along_y = dy / length;
    }
    // As much as a half circle covers if it is thin, all of it if it is thick.
    const float reach =
        half_width * std::clamp(0.785F + (half_width - 0.5F) * 0.215F, 0.785F, 1.0F);
    segment.first = first ? -reach : -2 * far_away;
    segment.last = last ? length + reach : 4 * far_away;
    return segment;
}

void add_segment(const Kernels &kernels, const Mask &mask, const Segment &segment) {
    const Area &band = mask.area;
    const float reach = segment.half_width + 0.75F;
    const float bottom = segment.y + segment.dy;
    const int first = std::max(band.y, round_down(std::min(segment.y, bottom) - reach));
    const int last = std::min(band.y + band.height, round_up(std::max(segment.y, bottom) + reach));
    for (int y = first; y < last; y++) {
        // Only the part of the segment that is near this row.
        float from = 0, to = 1;
        if (segment.dy != 0) {
            const float middle = static_cast<float>(y) + 0.5F - segment.y;
            const float a = (middle - reach) / segment.dy, b = (middle + reach) / segment.dy;
            from = std::clamp(std::min(a, b), 0.0F, 1.0F);
            to = std::clamp(std::max(a, b), 0.0F, 1.0F);
        }
        const float a = segment.x + from * segment.dx, b = segment.x + to * segment.dx;
        const int left = std::max(band.x, round_down(std::min(a, b) - reach));
        const int right = std::min(band.x + band.width, round_up(std::max(a, b) + reach));
        if (left < right) {
            kernels.add_segment(mask.data + (y - band.y) * mask.stride + (left - band.x), left, y,
                                right - left, segment);
        }
    }
}

// Coverage is added up in whole numbers. With fractions, the result could depend on
// where the damaged area begins.
constexpr int covered_pixel = 1 << 16;

std::uint32_t whole(float value) {
    return static_cast<std::uint32_t>(static_cast<std::int32_t>(value * covered_pixel));
}

// Adds the exact area to the right of an edge, as changes from pixel to pixel:
// the sum of a row up to a pixel is the part of that pixel that is covered.
// Edges that go down count positive, edges that go up negative.
void add_edge(std::uint32_t *sums, std::ptrdiff_t stride, const Area &band, Point from, Point to) {
    float sign = 1;
    if (from.y > to.y) {
        std::swap(from, to);
        sign = -1;
    }
    if (!(from.y < to.y)) {
        return;
    }
    const float slope = (to.x - from.x) / (to.y - from.y);
    const auto x_at = [&](float y) {
        return std::clamp(from.x + (y - from.y) * slope, std::min(from.x, to.x),
                          std::max(from.x, to.x));
    };
    const int right = band.x + band.width;
    const int last = std::min(band.y + band.height, round_up(to.y));
    for (int y = std::max(band.y, round_down(from.y)); y < last; y++) {
        const float begin = std::max(from.y, static_cast<float>(y));
        const float end = std::min(to.y, static_cast<float>(y + 1));
        const float height = (end - begin) * sign;
        float a = x_at(begin), b = x_at(end);
        if (a > b) {
            std::swap(a, b);
        }
        std::uint32_t *row = sums + (y - band.y) * stride;
        std::uint32_t before = 0;
        // The pixels that the edge runs through, then all to the right of it.
        const int first = std::clamp(round_down(a), band.x, right);
        const int behind = std::clamp(round_up(b), first, right);
        for (int x = first; x < behind; x++) {
            const auto cell = static_cast<float>(x);
            const float in = std::max(a, cell), out = std::min(b, cell + 1);
            const float right_of_it = cell + 1 - (in + out) / 2;
            const float covered =
                b > a ? ((in - a) + (out - in) * right_of_it) / (b - a) : right_of_it;
            const std::uint32_t now = whole(height * covered);
            row[x - band.x] += now - before;
            before = now;
        }
        if (behind < right) {
            row[behind - band.x] += whole(height) - before;
        }
    }
}

} // namespace

Line::Line(std::span<const Point> points, float width)
    : points_(points), half_width_(tame(width, 0, far_away) / 2) {
    Sides sides = sides_of(points);
    if (!(half_width_ > 0) || !(sides.x0 <= sides.x1)) {
        return;
    }
    const float reach = half_width_ + 1;
    sides = {sides.x0 - reach, sides.y0 - reach, sides.x1 + reach, sides.y1 + reach};
    pixels_ = sides.pixels();
}

void Line::draw(const Kernels &kernels, const Mask &mask) {
    const std::size_t pieces = std::max<std::size_t>(count_usable(points_), 2) - 1;
    std::size_t piece = 0;
    each_piece(points_, [&](Point from, Point to) {
        piece++;
        add_segment(kernels, mask,
                    make_segment(from, to, half_width_, piece == 1, piece == pieces));
    });
}

Graph::Graph(std::span<const Point> points, float base, std::vector<std::uint32_t> &sums)
    : points_(points), base_(tame(base, -far_away, far_away)), sums_(sums) {
    const Sides sides = sides_of(points);
    if (!std::isnan(base) && sides.x0 < sides.x1) {
        sides_ = {sides.x0, std::min(sides.y0, base_), sides.x1, std::max(sides.y1, base_)};
    }
}

void Graph::draw(const Kernels & /*kernels*/, const Mask &mask) {
    const Area &area = mask.area;
    const auto size = static_cast<std::size_t>(mask.stride * area.height);
    if (sums_.size() < size) {
        sums_.resize(size);
    }
    std::uint32_t *sums = sums_.data();
    std::fill_n(sums, size, 0U);
    bool any = false;
    Point first, last;
    each_piece(points_, [&](Point from, Point to) {
        if (!any) {
            first = from;
            any = true;
        }
        last = to;
        add_edge(sums, mask.stride, area, from, to);
    });
    add_edge(sums, mask.stride, area, last, {last.x, base_});
    add_edge(sums, mask.stride, area, {first.x, base_}, first);
    std::uint8_t *to = mask.data;
    for (int y = 0; y < area.height; y++, sums += mask.stride, to += mask.stride) {
        std::uint32_t sum = 0;
        for (int x = 0; x < area.width; x++) {
            sum += sums[x];
            // Below zero where the line is on the other side of the base.
            const std::uint32_t covered =
                std::min(sum >> 31 != 0 ? 0 - sum : sum, std::uint32_t{covered_pixel});
            to[x] = static_cast<std::uint8_t>((covered * 255 + covered_pixel / 2) / covered_pixel);
        }
    }
}

Arc::Arc(Point center, float radius, float width, float from, float sweep, bool round_ends) {
    if (!usable(center) || !std::isfinite(from) || std::isnan(sweep)) {
        return;
    }
    center = tamed(center);
    radius = tame(radius, 0, far_away);
    const float half_width = tame(width, 0, far_away) / 2;
    if (!(radius > 0 && half_width > 0) || sweep == 0) {
        return;
    }
    if (sweep < 0) {
        from += sweep;
        sweep = -sweep;
        if (!std::isfinite(from)) {
            from = 0;
        }
    }
    const auto direction = [](float degrees) {
        const float angle = std::fmod(degrees, 360.0F) * std::numbers::pi_v<float> / 180;
        return Point{std::sin(angle), -std::cos(angle)};
    };
    const Point begin = direction(from), end = direction(from + std::min(sweep, 360.0F));
    ring_ = {.x = center.x,
             .y = center.y,
             .radius = radius,
             .half_width = half_width,
             .begin_x = begin.y,
             .begin_y = -begin.x,
             .end_x = -end.y,
             .end_y = end.x,
             .full = sweep >= 360,
             .large = sweep > 180};
    round_ends_ = round_ends && !ring_.full;
    ends_[0] = {center.x + begin.x * radius, center.y + begin.y * radius};
    ends_[1] = {center.x + end.x * radius, center.y + end.y * radius};
    const float reach = radius + half_width + 1;
    pixels_ =
        Sides{center.x - reach, center.y - reach, center.x + reach, center.y + reach}.pixels();
}

void Arc::draw(const Kernels &kernels, const Mask &mask) {
    const Area &area = mask.area;
    const float reach = ring_.radius + ring_.half_width + 1;
    for (int y = area.y; y < area.y + area.height; y++) {
        // The row crosses the ring once, or twice around its hole.
        const float away = static_cast<float>(y) + 0.5F - ring_.y;
        const auto half_chord = [&](float to) {
            return to > 0 && to * to > away * away ? std::sqrt(to * to - away * away) : 0;
        };
        const float outer = half_chord(reach),
                    inner = half_chord(ring_.radius - ring_.half_width - 1);
        const auto add = [&](float low, float high) {
            const int left = std::max(area.x, round_down(low));
            const int right = std::min(area.x + area.width, round_up(high));
            if (left < right) {
                kernels.add_ring(mask.data + (y - area.y) * mask.stride + (left - area.x), left, y,
                                 right - left, ring_);
            }
        };
        if (inner > spare) {
            add(ring_.x - outer, ring_.x - inner);
            add(ring_.x + inner, ring_.x + outer);
        } else {
            add(ring_.x - outer, ring_.x + outer);
        }
    }
    if (round_ends_) {
        for (const Point &at : ends_) {
            add_segment(kernels, mask, make_segment(at, at, ring_.half_width));
        }
    }
}

} // namespace minnow::paint
