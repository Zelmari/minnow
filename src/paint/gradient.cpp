#include "paint/gradient.hpp"

#include <algorithm>
#include <cmath>
#include <limits>
#include <numbers>

namespace minnow::paint {
namespace {

void copy_color(Color color, float (&to)[4]) {
    const float alpha = color.alpha;
    to[0] = static_cast<float>(color.red) * alpha / 255;
    to[1] = static_cast<float>(color.green) * alpha / 255;
    to[2] = static_cast<float>(color.blue) * alpha / 255;
    to[3] = alpha;
}

// Ends a part at this position, where the next one begins.
void finish(GradientPart &part, float end, std::vector<GradientPart> &parts) {
    constexpr float narrow = 1e-6F; // sharper than anyone can see
    if (end - part.begin > narrow) {
        part.end = end;
        part.scale = std::isfinite(end - part.begin) ? 1 / (end - part.begin) : 0;
        parts.push_back(part);
        part.begin = end;
    }
}

void add_parts(std::span<const Stop> stops, std::vector<GradientPart> &parts) {
    constexpr float infinity = std::numeric_limits<float>::infinity();
    parts.clear();
    GradientPart part{-infinity, 0, 0, {}, {}};
    copy_color(stops[0].color, part.from);
    float position = -far_away;
    for (const Stop &stop : stops) {
        position = std::max(position, tame(stop.position, -far_away, far_away));
        copy_color(stop.color, part.to);
        finish(part, position, parts);
        copy_color(stop.color, part.from);
    }
    copy_color(stops.back().color, part.to);
    finish(part, infinity, parts);
}

} // namespace

Gradient gradient_of(const Fill &fill, const Sides &sides, std::vector<GradientPart> &parts) {
    Gradient gradient;
    const float width = sides.x1 - sides.x0, height = sides.y1 - sides.y0;
    gradient.x = sides.x0 + width / 2;
    gradient.y = sides.y0 + height / 2;
    const float angle = std::isfinite(fill.angle) ? std::fmod(fill.angle, 360.0F) : 0;
    if (fill.kind == Fill::Kind::radial) {
        gradient.kind = Gradient::Kind::radial;
        gradient.scale_x = std::numbers::sqrt2_v<float> / width;
        gradient.scale_y = std::numbers::sqrt2_v<float> / height;
    } else if (fill.kind == Fill::Kind::conic) {
        gradient.kind = Gradient::Kind::conic;
        gradient.start = angle < 0 ? angle / 360 + 1 : angle / 360;
    } else {
        float across = std::sin(angle * std::numbers::pi_v<float> / 180);
        float down = -std::cos(angle * std::numbers::pi_v<float> / 180);
        // Exactly horizontal and vertical ones are much faster.
        constexpr float tiny = 1e-6F;
        across = std::fabs(across) < tiny ? 0 : across;
        down = std::fabs(down) < tiny ? 0 : down;
        const float length = std::fabs(width * across) + std::fabs(height * down);
        gradient.scale_x = across / length;
        gradient.scale_y = down / length;
    }
    add_parts(fill.stops, parts);
    gradient.parts = parts.data();
    gradient.count = static_cast<int>(parts.size());
    return gradient;
}

} // namespace minnow::paint
