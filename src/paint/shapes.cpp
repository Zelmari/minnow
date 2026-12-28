#include "paint/shapes.hpp"

#include "paint/shade.hpp"

#include <array>
#include <cstring>
#include <limits>

namespace minnow::paint {
namespace {

enum { top_left, top_right, bottom_right, bottom_left };

std::uint8_t to_level(float coverage) {
    return static_cast<std::uint8_t>(std::clamp(coverage, 0.0F, 1.0F) * 255.0F + 0.5F);
}

// Writes what the span says about the pixels from begin to end into the mask,
// where it is not there already.
void spell_out(const Row &row, const Span &span, std::uint8_t *mask, int begin, int end) {
    const auto set = [&](int from, int to, int level) {
        from = std::max(from, begin);
        to = std::min(to, end);
        if (from < to) {
            std::memset(mask + (from - row.left), level, static_cast<std::size_t>(to - from));
        }
    };
    if (span.empty()) {
        return set(begin, end, 0);
    }
    set(begin, span.begin, 0);
    set(span.even_begin, span.even_end, span.level);
    set(span.end, end, 0);
}

using Mix = void (*)(std::uint8_t *, const std::uint8_t *, int);

// Applies the other span to the first one. Pixels that are even in both stay even.
void combine(const Row &row, Span &span, std::uint8_t *mask, const Span &other,
             std::uint8_t *other_mask, Mix mix) {
    int even_begin = std::max(span.even_begin, other.even_begin);
    int even_end = std::min(span.even_end, other.even_end);
    if (even_begin >= even_end) {
        even_begin = even_end = span.end;
    }
    const auto part = [&](int begin, int end) {
        if (begin < end) {
            spell_out(row, span, mask, begin, end);
            spell_out(row, other, other_mask, begin, end);
            mix(mask + (begin - row.left), other_mask + (begin - row.left), end - begin);
        }
    };
    part(span.begin, even_begin);
    part(even_end, span.end);
    auto level = static_cast<std::uint8_t>(span.level);
    const auto other_level = static_cast<std::uint8_t>(other.level);
    mix(&level, &other_level, 1);
    span = {span.begin, span.end, even_begin, even_end, level};
}

} // namespace

void restrict_to(const Row &row, Span &span, std::uint8_t *mask, const Span &other,
                 std::uint8_t *other_mask, Mix mix) {
    if (other.empty() || span.empty()) {
        span = {};
        return;
    }
    // Less to look at: the mask counts only between begin and end.
    span.begin = std::max(span.begin, other.begin);
    span.end = std::min(span.end, other.end);
    span.even_begin = std::clamp(span.even_begin, span.begin, std::max(span.begin, span.end));
    span.even_end = std::clamp(span.even_end, span.even_begin, std::max(span.begin, span.end));
    if (!span.empty()) {
        combine(row, span, mask, other, other_mask, mix);
    }
}

Area Sides::pixels() const {
    if (empty()) {
        return {};
    }
    const int x = round_down(x0), y = round_down(y0);
    return {x, y, round_up(x1) - x, round_up(y1) - y};
}

Sides sides_of(const Rect &rect) {
    const auto limited = [](float value) { return std::clamp(value, -far_away, far_away); };
    const float right = rect.x + rect.width, bottom = rect.y + rect.height;
    // Also false if one of them is not a number.
    if (!(rect.width > 0 && rect.height > 0 && right > rect.x && bottom > rect.y)) {
        return {};
    }
    return {limited(rect.x), limited(rect.y), limited(right), limited(bottom)};
}

Radii radii_of(const Sides &sides, const Corners &corners) {
    float radius[4] = {corners.top_left, corners.top_right, corners.bottom_right,
                       corners.bottom_left};
    for (float &value : radius) {
        value = tame(value, 0, 2 * far_away);
    }
    const float width = sides.x1 - sides.x0, height = sides.y1 - sides.y0;
    float factor = 1;
    const auto fit = [&](float side, float a, float b) {
        if (a + b > side) {
            factor = std::min(factor, side / (a + b));
        }
    };
    fit(width, radius[top_left], radius[top_right]);
    fit(width, radius[bottom_left], radius[bottom_right]);
    fit(height, radius[top_left], radius[bottom_left]);
    fit(height, radius[top_right], radius[bottom_right]);
    Radii radii;
    for (int i = 0; i < 4; i++) {
        radii.x[i] = radii.y[i] = radius[i] * factor;
    }
    return radii;
}

RoundedBox::RoundedBox(const Sides &the_sides, const Radii &the_radii)
    : sides(the_sides), radii(the_radii) {
    for (int i = 0; i < 4; i++) {
        if (!(radii.x[i] > 0 && radii.y[i] > 0)) {
            radii.x[i] = radii.y[i] = 0;
        }
    }
    const float top = std::max(radii.y[top_left], radii.y[top_right]);
    const float bottom = std::max(radii.y[bottom_left], radii.y[bottom_right]);
    straight_begin_ = std::max(round_up(sides.y0), round_up(sides.y0 + top - 0.5F));
    straight_end_ = std::min(round_down(sides.y1), round_down(sides.y1 - bottom - 0.5F) + 1);
}

int RoundedBox::alike(int y) const {
    return y >= straight_begin_ && y < straight_end_ ? straight_end_ - y : 1;
}

bool RoundedBox::covers(const Area &area) const {
    const auto x = static_cast<float>(area.x), y = static_cast<float>(area.y);
    const float right = x + static_cast<float>(area.width);
    const float bottom = y + static_cast<float>(area.height);
    if (x < sides.x0 || right > sides.x1 || y < sides.y0 || bottom > sides.y1) {
        return false;
    }
    const float left_radius = std::max(radii.x[top_left], radii.x[bottom_left]);
    const float right_radius = std::max(radii.x[top_right], radii.x[bottom_right]);
    const bool between_rows = area.y >= straight_begin_ && area.y + area.height <= straight_end_;
    return between_rows || (x >= sides.x0 + left_radius && right <= sides.x1 - right_radius);
}

Span RoundedBox::row(const Kernels &kernels, const Row &row, std::uint8_t *mask) const {
    const float height = shade::overlap(sides.y0, sides.y1, static_cast<float>(row.y));
    Span span{.begin = std::max(row.left, round_down(sides.x0)),
              .end = std::min(row.right, round_up(sides.x1))};
    if (height <= 0 || span.empty()) {
        return {};
    }
    span.level = to_level(height);
    int even_begin = round_up(sides.x0), even_end = round_down(sides.x1);

    const float middle = static_cast<float>(row.y) + 0.5F;
    // The corner that this row runs through on one side, if any.
    const auto find_corner = [&](int above, int below, float side) {
        CornerRow corner{sides.x0, sides.x1, height, 0, 0, side, 0, 0};
        int which = above;
        corner.y = sides.y0 + radii.y[above] - middle;
        // A sharp one leaves its row to the other, which can be as high as the box.
        if (!(corner.y > 0 && radii.x[above] > 0)) {
            which = below;
            corner.y = middle - (sides.y1 - radii.y[below]);
        }
        if (corner.y > 0 && radii.x[which] > 0) {
            corner.ix = 1 / radii.x[which];
            corner.iy = 1 / radii.y[which];
            corner.center = side < 0 ? sides.x0 + radii.x[which] : sides.x1 - radii.x[which];
        }
        return corner;
    };
    // How far from its center the corner covers whole pixels, and where it ends.
    const auto reach = [](const CornerRow &corner, float more) {
        const float radius = 1 / corner.ix + more;
        return corner.y < radius ? std::sqrt(radius * radius - corner.y * corner.y) : 0.0F;
    };
    const CornerRow left = find_corner(top_left, bottom_left, -1);
    const CornerRow right = find_corner(top_right, bottom_right, 1);
    constexpr float margin = 0.75F; // more than half the diagonal of a pixel
    if (left.ix > 0) {
        const bool round = left.ix == left.iy;
        const float full = left.center - (round ? reach(left, -margin) : 0);
        even_begin = std::max(even_begin, round_up(full - 0.5F));
        if (round) {
            span.begin = std::max(span.begin, round_up(left.center - reach(left, margin) - 0.5F));
        }
    }
    if (right.ix > 0) {
        const bool round = right.ix == right.iy;
        const float full = right.center + (round ? reach(right, -margin) : 0);
        even_end = std::min(even_end, round_down(full - 0.5F) + 1);
        if (round) {
            span.end =
                std::min(span.end, round_down(right.center + reach(right, margin) - 0.5F) + 1);
        }
    }
    if (span.empty()) {
        return {};
    }
    span.even_begin = std::clamp(even_begin, span.begin, span.end);
    span.even_end = std::clamp(even_end, span.even_begin, span.end);

    const auto edge = [&](int begin, int end, const CornerRow &corner) {
        std::uint8_t *to = mask + (begin - row.left);
        if (begin < end && corner.ix > 0) {
            kernels.corner(to, begin, end - begin, corner);
        } else {
            for (int x = begin; x < end; x++) {
                *to++ =
                    to_level(shade::overlap(sides.x0, sides.x1, static_cast<float>(x)) * height);
            }
        }
    };
    edge(span.begin, span.even_begin, left);
    edge(span.even_end, span.end, right);
    // Large corners across from each other, such as those inside of a thick border, can
    // both reach the same pixels. Until now these have only the one on the left.
    const int both_end = std::min(even_begin, span.end);
    for (int x = std::max(even_end, span.begin); right.ix > 0 && x < both_end;) {
        std::array<std::uint8_t, 64 + spare> other;
        const int count = std::min(both_end - x, 64);
        kernels.corner(other.data(), x, count, right);
        for (int i = 0; i < count; i++, x++) {
            std::uint8_t &level = mask[x - row.left];
            level = std::min(level, other[static_cast<std::size_t>(i)]);
        }
    }
    return span;
}

RoundedBox inside_of(const RoundedBox &box, const Edges &width) {
    const float left = tame(width.left, 0, far_away), right = tame(width.right, 0, far_away);
    const float top = tame(width.top, 0, far_away), bottom = tame(width.bottom, 0, far_away);
    const Sides inner{box.sides.x0 + left, box.sides.y0 + top, box.sides.x1 - right,
                      box.sides.y1 - bottom};
    if (inner.empty()) {
        return {};
    }
    Radii radii = box.radii;
    for (const int i : {top_left, top_right, bottom_right, bottom_left}) {
        const bool on_left = i == top_left || i == bottom_left;
        const bool on_top = i == top_left || i == top_right;
        radii.x[i] = std::max(0.0F, radii.x[i] - (on_left ? left : right));
        radii.y[i] = std::max(0.0F, radii.y[i] - (on_top ? top : bottom));
    }
    return {inner, radii};
}

BorderShape::BorderShape(const RoundedBox &box, const Edges &width, Scratch &scratch)
    : outer_(box), inner_(inside_of(box, width)), scratch_(scratch) {}

Span BorderShape::row(const Kernels &kernels, const Row &row, std::uint8_t *mask) const {
    Span span = outer_.row(kernels, row, mask);
    if (!span.empty() && !inner_.sides.empty()) {
        const Span inner = inner_.row(kernels, row, scratch_.mask.data());
        if (!inner.empty()) {
            combine(row, span, mask, inner, scratch_.mask.data(), kernels.subtract);
        }
    }
    return span;
}

int BorderShape::alike(int y) const {
    return inner_.sides.empty() ? outer_.alike(y) : std::min(outer_.alike(y), inner_.alike(y));
}

namespace {

// How far a blurred edge reaches, in standard deviations. Beyond this less than
// half a level is left.
constexpr float shadow_reach = 3;
// Which rows count for another one. Many of them add up, so this is further.
constexpr float row_reach = 3.5F;

// Exactly 0 or 1 beyond the reach, so that rows further inside are all alike.
float settled(float x) {
    return x >= row_reach ? 1 : x <= -row_reach ? 0 : shade::normal(x);
}

} // namespace

float deviation_of(const Shadow &shadow) {
    const float blur = tame(shadow.blur, 0, far_away);
    return blur > 0 ? std::max(blur / 2, shade::least_deviation) : 0;
}

RoundedBox caster_of(const RoundedBox &box, const Shadow &shadow) {
    const float spread = tame(shadow.spread, -far_away, far_away);
    const float grow = shadow.inside ? -spread : spread;
    const float x = tame(shadow.x, -far_away, far_away), y = tame(shadow.y, -far_away, far_away);
    const Sides sides{box.sides.x0 + x - grow, box.sides.y0 + y - grow, box.sides.x1 + x + grow,
                      box.sides.y1 + y + grow};
    // Growing makes round corners rounder but keeps sharp ones sharp, as in CSS.
    float radius[4];
    for (int i = 0; i < 4; i++) {
        const float r = box.radii.x[i];
        const float ratio = grow > 0 && r < grow ? r / grow - 1 : 0;
        radius[i] = r > 0 ? r + grow * (1 + ratio * ratio * ratio) : 0;
    }
    if (sides.empty()) {
        return {};
    }
    return {sides, radii_of(sides, {radius[0], radius[1], radius[2], radius[3]})};
}

ShadowShape::ShadowShape(const RoundedBox &box, const Shadow &shadow, Scratch &scratch)
    : box_(box), inside_(shadow.inside), scratch_(scratch) {
    caster_ = caster_of(box, shadow);
    deviation_ = deviation_of(shadow);
    sharp_ = deviation_ <= 0;
    scratch_.samples.clear();
    if (caster_.sides.empty() || sharp_) {
        return;
    }
    const Sides &sides = caster_.sides;
    const auto &round = caster_.radii.x;
    const float above = std::max(round[top_left], round[top_right]);
    const float below = std::max(round[bottom_left], round[bottom_right]);
    middle_top_ = sides.y0 + above;
    middle_bottom_ = sides.y1 - below;
    scratch_.samples.push_back({0, 0, sides.x0, sides.x1, 0});
    add_corners(sides.y0, above, false);
    add_corners(sides.y1, below, true);

    const float reach = shadow_reach * deviation_;
    float inner_left = sides.x0, inner_right = sides.x1;
    for (const ShadowSample &sample : scratch_.samples) {
        inner_left = std::max(inner_left, sample.left);
        inner_right = std::min(inner_right, sample.right);
    }
    left_ = {round_down(sides.x0 - reach), round_up(inner_left + reach)};
    right_ = {round_down(inner_right - reach), round_up(sides.x1 + reach)};
    if (left_.end > right_.begin) {
        // Both sides matter everywhere.
        left_.end = right_.end;
        right_.begin = left_.begin;
    }
}

void ShadowShape::add_corners(float outermost, float radius, bool below) {
    if (radius <= 0) {
        return;
    }
    const auto inset = [](float corner, float depth) {
        const float up = corner - depth;
        return up > 0 ? corner - std::sqrt(corner * corner - up * up) : 0;
    };
    const auto &round = caster_.radii.x;
    // More would be needed only for shadows with corners of thousands of pixels.
    const int parts = std::min(shade::shadow_parts(radius, deviation_), 1024);
    for (int i = 0; i < parts * 4; i++) {
        const shade::ShadowNode node = shade::shadow_node(i, parts);
        const float depth = node.depth * radius;
        scratch_.samples.push_back(
            {.y = below ? outermost - depth : outermost + depth,
             .weight = node.weight * radius / deviation_,
             .left = caster_.sides.x0 + inset(round[below ? bottom_left : top_left], depth),
             .right = caster_.sides.x1 - inset(round[below ? bottom_right : top_right], depth),
             .now = 0});
    }
}

Area shadow_area(const RoundedBox &box, const RoundedBox &caster, float deviation, bool inside) {
    if (inside) {
        return box.sides.pixels();
    }
    Sides sides = caster.sides;
    if (sides.empty()) {
        return {};
    }
    const float more = shadow_reach * deviation;
    sides = {sides.x0 - more, sides.y0 - more, sides.x1 + more, sides.y1 + more};
    return sides.pixels();
}

Area ShadowShape::pixels() const {
    return shadow_area(box_, caster_, deviation_, inside_);
}

int ShadowShape::alike(int y) const {
    if (caster_.sides.empty()) {
        return inside_ ? box_.alike(y) : 1;
    }
    int rows = box_.alike(y);
    if (sharp_) {
        return std::min(rows, caster_.alike(y));
    }
    const float reach = row_reach * deviation_;
    const int begin = round_up(middle_top_ + reach), end = round_down(middle_bottom_ - reach);
    rows = std::min(rows, y >= begin && y < end ? end - y : 1);
    return rows;
}

float ShadowShape::find_nearby(int y) const {
    if (sharp_ || caster_.sides.empty()) {
        return 0;
    }
    const float middle = static_cast<float>(y) + 0.5F, scale = 1 / deviation_;
    float total = 0;
    scratch_.nearby.clear();
    for (std::size_t i = 0; i < scratch_.samples.size(); i++) {
        ShadowSample &sample = scratch_.samples[i];
        if (i == 0) {
            sample.now = settled((middle - middle_top_) * scale) -
                         settled((middle - middle_bottom_) * scale);
        } else {
            const float away = (middle - sample.y) * scale;
            sample.now = std::fabs(away) < row_reach ? sample.weight * shade::gaussian(away) : 0;
        }
        // With a large corner above on one side and one below on the other, both count
        // the rows in between, and the middle takes one of them away again.
        if (std::fabs(sample.now) > 1e-4F) {
            total += sample.now;
            scratch_.nearby.push_back(static_cast<int>(i));
        }
    }
    return total;
}

const float *ShadowShape::edge(const Kernels &kernels, const Row &row, int sample, bool right,
                               int x) const {
    const auto clipped = [&](Side side) {
        const int begin = std::clamp(side.begin, row.left, row.right);
        return Side{begin, std::clamp(side.end, begin, row.right)};
    };
    const Side left_side = clipped(left_), right_side = clipped(right_);
    const auto left_width = static_cast<std::size_t>(left_side.end - left_side.begin) + spare;
    const auto width =
        left_width + static_cast<std::size_t>(right_side.end - right_side.begin) + spare;
    const std::size_t count = scratch_.samples.size();
    const float scale = 1 / deviation_;
    const auto fill = [&](float *to, const ShadowSample &from) {
        kernels.blurred_edge(to, left_side.begin, left_side.end - left_side.begin, from.left,
                             scale);
        kernels.blurred_edge(to + left_width, right_side.begin, right_side.end - right_side.begin,
                             from.right, -scale);
    };
    // Shadows with huge corners would need too much room.
    constexpr std::size_t most = 1 << 15;
    const bool keep = width * count <= most;
    if (edges_begin_ != row.left || edges_end_ != row.right) {
        edges_begin_ = row.left;
        edges_end_ = row.right;
        const std::size_t size = keep ? width * count : width;
        if (scratch_.edges.size() < size) {
            scratch_.edges.resize(size);
        }
        for (std::size_t i = 0; keep && i < count; i++) {
            fill(scratch_.edges.data() + i * width, scratch_.samples[i]);
        }
    }
    float *found = scratch_.edges.data();
    if (keep) {
        found += static_cast<std::size_t>(sample) * width;
    } else {
        fill(found, scratch_.samples[static_cast<std::size_t>(sample)]);
    }
    return right ? found + left_width + (x - right_side.begin) : found + (x - left_side.begin);
}

Span ShadowShape::blurred(const Kernels &kernels, const Row &row, int first, int last,
                          std::uint8_t *mask, float strength) const {
    if (first >= last || caster_.sides.empty()) {
        return {};
    }
    if (sharp_) {
        return caster_.row(kernels, {row.y, first, last}, mask + (first - row.left));
    }
    const float reach = shadow_reach * deviation_;
    float left = caster_.sides.x0, right = caster_.sides.x1;
    for (const int i : scratch_.nearby) {
        left = std::max(left, scratch_.samples[static_cast<std::size_t>(i)].left);
        right = std::min(right, scratch_.samples[static_cast<std::size_t>(i)].right);
    }
    Span span{.begin = std::max(first, left_.begin),
              .end = std::min(last, right_.end),
              .level = to_level(strength)};
    if (span.empty() || strength <= 0) {
        return {};
    }
    // Where the blur of the left side ends and that of the right side begins.
    int even_begin = round_up(left + reach), even_end = round_down(right - reach);
    const bool apart = left_.end <= right_.begin;
    if (!apart) {
        even_begin = even_end = span.end;
    }
    span.even_begin = std::clamp(even_begin, span.begin, span.end);
    span.even_end = std::clamp(even_end, span.even_begin, span.end);

    const auto shade_part = [&](int begin, int end, bool left_side, bool right_side) {
        if (begin >= end) {
            return;
        }
        float *sums = scratch_.sums.data();
        std::fill_n(sums, end - begin, 0.0F);
        for (const int i : scratch_.nearby) {
            const float weight = scratch_.samples[static_cast<std::size_t>(i)].now;
            if (left_side) {
                kernels.add_row(sums, edge(kernels, row, i, false, begin), end - begin, weight);
            }
            if (right_side) {
                kernels.add_row(sums, edge(kernels, row, i, true, begin), end - begin, weight);
            }
        }
        // Each side is 1 inside. Together that is one too many.
        kernels.finish_mask(mask + (begin - row.left), sums, end - begin,
                            left_side && right_side ? -strength : 0);
    };
    shade_part(span.begin, span.even_begin, true, !apart);
    shade_part(span.even_end, span.end, false, true);
    return span;
}

Span ShadowShape::row(const Kernels &kernels, const Row &row, std::uint8_t *mask) const {
    std::uint8_t *other = scratch_.mask.data();
    const float strength = find_nearby(row.y);
    if (inside_) {
        Span span = box_.row(kernels, row, mask);
        if (!span.empty()) {
            const Span light = blurred(kernels, row, span.begin, span.end, other, strength);
            if (!light.empty()) {
                // box * (1 - light)
                Span dark{span.begin, span.end, light.even_begin, light.even_end,
                          255 - light.level};
                spell_out(row, light, other, span.begin, light.begin);
                spell_out(row, light, other, light.end, span.end);
                for (int x = span.begin; x < span.end; x++) {
                    if (x == light.even_begin) {
                        x = light.even_end;
                        if (x >= span.end) {
                            break;
                        }
                    }
                    std::uint8_t &value = other[x - row.left];
                    value = static_cast<std::uint8_t>(255 - value);
                }
                restrict_to(row, span, mask, dark, other, kernels.multiply);
            }
        }
        return span;
    }

    const Span hole = box_.row(kernels, row, other);
    if (hole.empty()) {
        return blurred(kernels, row, row.left, row.right, mask, strength);
    }
    // Nothing shows where the box covers everything, so leave that out.
    const bool solid = hole.level == 255 && hole.even_begin < hole.even_end;
    const int hole_begin = solid ? hole.even_begin : row.right;
    const int hole_end = solid ? hole.even_end : row.right;
    const Span before = blurred(kernels, row, row.left, hole_begin, mask, strength);
    const Span after = blurred(kernels, row, hole_end, row.right, mask, strength);
    spell_out(row, before, mask, row.left, hole_begin);
    spell_out(row, after, mask, hole_end, row.right);
    // Fade out along the edge of the box.
    spell_out(row, hole, other, hole.begin, solid ? hole.even_begin : hole.end);
    for (int x = hole.begin; x < hole.end; x++) {
        if (x == hole_begin) {
            x = hole_end;
            if (x >= hole.end) {
                break;
            }
        }
        std::uint8_t &value = mask[x - row.left];
        const float covered = static_cast<float>(other[x - row.left]) / 255;
        value = to_level(static_cast<float>(value) / 255 * shade::beside(covered));
    }
    return {.begin = before.empty() ? hole_begin : before.begin,
            .end = after.empty() ? hole_end : after.end,
            .even_begin = hole_begin,
            .even_end = hole_end,
            .level = 0};
}

} // namespace minnow::paint
