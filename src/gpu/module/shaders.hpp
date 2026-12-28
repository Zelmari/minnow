#pragma once

// The shaders of the GPU module, in GLSL ES 3.00. The formulas are those of
// paint/shade.hpp and have the same names there.
namespace minnow::gpu {

// Where things are in the array `values`.
namespace value {
inline constexpr int box = 0;     // sides, then radii in x and in y
inline constexpr int other = 3;   // the inside of a border or what casts a shadow
inline constexpr int color = 6;   // premultiplied
inline constexpr int level = 7;   // opacity, deviation of a shadow
inline constexpr int from = 8;    // where a gradient or picture begins, and its scale
inline constexpr int item = 9;    // place and size in the texture, or how a gradient starts
inline constexpr int clips = 10;  // like boxes
inline constexpr int parts = 34;  // of a gradient: begin, end, scale; from; to
inline constexpr int count = 202; // OpenGL ES guarantees 224
} // namespace value
inline constexpr int most_clips = (value::parts - value::clips) / 3;
inline constexpr int most_parts = (value::count - value::parts) / 3;

// What limits a drawing. From outer_shadow on, the coverage is multiplied with
// that of the clip. For the others, the smaller one counts.
enum class Shape { everything, box, border, outer_shadow, inner_shadow, mask };
enum class Source { color, linear, radial, conic, pixels, scaled, smooth_scaled };

// `minnow_place` is where the target begins in the window, and its scale.
inline constexpr const char *vertex_shader = R"(#version 300 es
uniform vec4 minnow_place;
layout(location = 0) in vec4 corner;
out vec2 minnow_texel;
void main() {
    minnow_texel = corner.zw;
    gl_Position = vec4((corner.xy - minnow_place.xy) * minnow_place.zw - 1.0, 0.0, 1.0);
}
)";

// Begins every fragment shader.
inline constexpr const char *fragment_start = R"(#version 300 es
precision highp float;
precision highp int;
precision highp sampler2D;
)";

// Coverage and clips, for all fragment shaders that draw something.
inline constexpr const char *common_shader = R"(
uniform vec4 minnow_place;
uniform ivec4 kind;
uniform vec4 values[202];

float half_plane(float distance, vec2 n) {
    vec2 a = abs(n);
    float away = abs(distance), wide = max(max(a.x, a.y), 1e-6), narrow = min(a.x, a.y);
    float left = max((wide + narrow) * 0.5 - away, 0.0);
    float triangle = left * left / max(2.0 * wide * narrow, 1e-9);
    float outside = away <= (wide - narrow) * 0.5 ? 0.5 - away / wide : triangle;
    return distance < 0.0 ? 1.0 - outside : outside;
}

float ellipse(vec2 at, vec2 inverse) {
    vec2 u = at * inverse, g = u * inverse;
    float level = max(length(u), 1e-12), slope = max(length(g), 1e-12);
    vec2 n = g / slope;
    float bend = slope / level;
    vec2 square = inverse * inverse;
    float radius = max(bend * bend * bend / (square.x * square.y), 0.5);
    float wide = max(abs(n.x), abs(n.y));
    float distance = level * (level - 1.0) / slope;
    return half_plane(distance + 1.0 / (24.0 * radius * wide * wide), n);
}

float corner(float covered, vec2 outward, vec2 radius) {
    return radius.x > 0.0 && outward.x > 0.0 && outward.y > 0.0
        ? min(covered, ellipse(outward, 1.0 / radius)) : covered;
}

// The rounded box at this place in the values.
float box(int i, vec2 p) {
    vec4 sides = values[i], x = values[i + 1], y = values[i + 2];
    vec2 inside = min(sides.zw, p + 0.5) - max(sides.xy, p - 0.5);
    if (inside.x <= 0.0 || inside.y <= 0.0) {
        return 0.0;
    }
    float covered = inside.x * inside.y;
    vec2 low = sides.xy - p, high = p - sides.zw;
    covered = corner(covered, vec2(low.x + x.x, low.y + y.x), vec2(x.x, y.x));
    covered = corner(covered, vec2(high.x + x.y, low.y + y.y), vec2(x.y, y.y));
    covered = corner(covered, vec2(high.x + x.z, high.y + y.z), vec2(x.z, y.z));
    return corner(covered, vec2(low.x + x.w, high.y + y.w), vec2(x.w, y.w));
}

float clips(vec2 p) {
    float covered = 1.0;
    for (int i = 0; i < kind.z; i++) {
        covered = min(covered, box(10 + 3 * i, p));
    }
    return covered;
}
)";

inline constexpr const char *main_shader = R"(
uniform sampler2D mask;
uniform sampler2D picture;
in vec2 minnow_texel;
out vec4 result;

float normal(float x) {
    float z = abs(x) * 0.70710678;
    float power = 1.0 + (0.278393 + (0.230389 + (0.000972 + 0.078108 * z) * z) * z) * z;
    power *= power;
    power *= power;
    return x < 0.0 ? 0.5 / power : 1.0 - 0.5 / power;
}

float turn(vec2 p) {
    vec2 a = abs(p);
    float q = min(a.x, a.y) / max(max(a.x, a.y), 1e-12), s = q * q;
    float angle = q * (0.15913362 + s * (-0.05256880 + s * (0.02867030 +
                  s * (-0.01354930 + s * 0.00331600))));
    angle = a.x > a.y ? 0.25 - angle : angle;
    angle = p.y > 0.0 ? 0.5 - angle : angle;
    return p.x < 0.0 ? 1.0 - angle : angle;
}

float settled(float x) {
    return x >= 3.5 ? 1.0 : x <= -3.5 ? 0.0 : normal(x);
}

float inset(float radius, float depth) {
    float up = radius - depth;
    return up > 0.0 ? radius - sqrt(radius * radius - up * up) : 0.0;
}

// The rows of the corners above or below. `depth` is how far the pixel is inside of
// the outermost row, `radii` are those on the left and on the right.
float corner_rows(float x, float depth, vec2 radii, float scale) {
    const float quarter = 1.57079633;
    const vec4 points = vec4(-0.86113631, -0.33998104, 0.33998104, 0.86113631);
    const vec4 weights = vec4(0.34785485, 0.65214515, 0.65214515, 0.34785485);
    float radius = max(radii.x, radii.y);
    if (radius <= 0.0) {
        return 0.0;
    }
    int parts = min(1 + int(radius * scale / 2.0), 1024);
    // Only the parts of the quarter circle that are near this row.
    vec2 near = clamp((depth + vec2(-3.5, 3.5) / scale) / radius, 0.0, 1.0);
    if (near.y <= 0.0 || near.x >= 1.0) {
        return 0.0;
    }
    ivec2 range = ivec2(acos(1.0 - near) / quarter * float(parts));
    float sum = 0.0;
    for (int part = max(range.x - 1, 0); part <= min(range.y + 1, parts - 1); part++) {
        for (int i = 0; i < 4; i++) {
            float angle = (float(part) + 0.5 + 0.5 * points[i]) * quarter / float(parts);
            float row = (1.0 - cos(angle)) * radius;
            float away = (depth - row) * scale;
            if (abs(away) < 3.5) {
                float weight = weights[i] * 0.5 * quarter / float(parts) * sin(angle) * radius * scale;
                float left = values[3].x + inset(radii.x, row);
                float right = values[3].z - inset(radii.y, row);
                sum += weight * 0.39894228 * exp(-0.5 * away * away) *
                       (normal((x - left) * scale) - normal((x - right) * scale));
            }
        }
    }
    return sum;
}

float shadow(vec2 p) {
    vec4 sides = values[3], radii = values[4];
    if (sides.z <= sides.x) {
        return 0.0;
    }
    float deviation = values[7].y;
    if (deviation <= 0.0) {
        return box(3, p);
    }
    float scale = 1.0 / deviation;
    float top = sides.y + max(radii.x, radii.y), bottom = sides.w - max(radii.z, radii.w);
    float middle = settled((p.y - top) * scale) - settled((p.y - bottom) * scale);
    float sum = middle * (normal((p.x - sides.x) * scale) - normal((p.x - sides.z) * scale));
    sum += corner_rows(p.x, p.y - sides.y, radii.xy, scale);
    sum += corner_rows(p.x, sides.w - p.y, radii.wz, scale);
    return clamp(sum, 0.0, 1.0);
}

float shape(vec2 p) {
    switch (kind.x) {
    case 1:
        return box(0, p);
    case 2:
        return max(box(0, p) - box(3, p), 0.0);
    case 3: {
        float covered = box(0, p);
        // Nothing shows where the box covers everything.
        return covered >= 1.0 ? 0.0 : shadow(p) * (1.0 - covered) / (1.0 - 0.9 * covered);
    }
    case 4: {
        float covered = box(0, p);
        return covered <= 0.0 ? 0.0 : covered * (1.0 - shadow(p));
    }
    case 5:
        return texelFetch(mask, ivec2(minnow_texel), 0).r;
    }
    return 1.0;
}

vec4 gradient(float t) {
    int i = 34;
    for (int part = 1; part < int(values[9].y) && t >= values[i].y; part++) {
        i += 3;
    }
    float along = values[i].z == 0.0 ? 0.0 : (t - values[i].x) * values[i].z;
    return mix(values[i + 1], values[i + 2], along);
}

// The average of what lies under the pixel, but at least one source pixel.
vec4 scaled(vec2 p) {
    vec2 scale = values[8].zw, size = values[9].zw;
    vec2 center = (p - values[8].xy) * scale, reach = max(vec2(1.0), scale) * 0.5;
    vec2 low = max(vec2(0.0), center - reach), high = min(size, center + reach);
    vec2 nearest = floor(clamp(center, vec2(0.0), size - 1.0));
    bvec2 enough = greaterThan(high - low, vec2(1e-3));
    low = mix(nearest, low, enough);
    high = mix(nearest + 1.0, high, enough);
    ivec2 first = ivec2(floor(low)), last = min(ivec2(ceil(high)), ivec2(size)) - 1;
    // Pictures made more than 64 times smaller are sampled only here and there.
    ivec2 leap = (last - first) / 64 + 1;
    ivec2 item = ivec2(values[9].xy);
    vec4 sum = vec4(0.0);
    float total = 0.0;
    for (int y = first.y; y <= last.y; y += leap.y) {
        for (int x = first.x; x <= last.x; x += leap.x) {
            vec2 at = vec2(x, y);
            vec2 part = max(min(high, at + 1.0) - max(low, at), 0.0);
            sum += part.x * part.y * texelFetch(picture, item + ivec2(x, y), 0);
            total += part.x * part.y;
        }
    }
    return sum / max(total, 1e-6);
}

vec4 source(vec2 p) {
    vec4 from = values[8];
    vec2 along = (p - from.xy) * from.zw;
    switch (kind.y) {
    case 1:
        return gradient(0.5 + (along.x + along.y));
    case 2:
        return gradient(length(along));
    case 3: {
        float t = turn(p - from.xy) - values[9].x;
        return gradient(t < 0.0 ? t + 1.0 : t);
    }
    case 4:
        return texelFetch(picture, ivec2(p - from.xy + values[9].xy), 0);
    case 5:
        return scaled(p);
    case 6:
        return texture(picture, along);
    }
    return values[6];
}

void main() {
    vec2 p = gl_FragCoord.xy + minnow_place.xy;
    float covered = shape(p), clipped = clips(p);
    covered = kind.x >= 3 ? covered * clipped : min(covered, clipped);
    if (covered <= 0.0) {
        discard;
    }
    vec4 color = source(p);
    if (kind.w != 0) {
        color = values[6] * color.a;
    }
    result = color * (covered * values[7].x);
}
)";

// Come before and after a shader of the user. As much as possible comes before, where
// no macro of the user can change it, and with names that are free again after that. The
// vertex shader is the same for all, so its names must be unusual to begin with.
inline constexpr const char *user_start = R"(
#define kind minnow_kind
#define values minnow_values
#define half_plane minnow_half_plane
#define ellipse minnow_ellipse
#define corner minnow_corner
#define box minnow_box
#define clips minnow_clips
)";
inline constexpr const char *user_names = R"(
vec2 minnow_position;
float minnow_covered;
out vec4 minnow_result;
void minnow_begin() {
    vec2 p = gl_FragCoord.xy + minnow_place.xy;
    minnow_covered = min(box(0, p), clips(p)) * values[7].x;
    if (minnow_covered <= 0.0) {
        discard;
    }
    minnow_position = p - values[0].xy;
}
void minnow_end(vec4 result) {
    // Mistakes such as a division by 0 leave holes instead of spreading.
    result = any(isnan(result)) ? vec4(0.0) : clamp(result, 0.0, 1.0);
    minnow_result = vec4(result.rgb, 1.0) * (result.a * minnow_covered);
}
#undef kind
#undef values
#undef half_plane
#undef ellipse
#undef corner
#undef box
#undef clips
uniform vec2 size;
#line 1
)";
// The number of a file, by which mistakes in user_main can be told from others.
inline constexpr unsigned user_main_file = 99;
// The empty line is for a source that ends with a backslash.
inline constexpr const char *user_main = R"(

#line 1 99
void main() {
    minnow_begin();
    minnow_end(color(minnow_position));
}
)";

// Makes a picture half as large, or blurs it in one direction. values[0] is the
// distance to the next sample and values[1].x the deviation, 0 to make it smaller.
inline constexpr const char *blur_shader = R"(
uniform sampler2D picture;
uniform vec4 values[2];
in vec2 minnow_texel;
out vec4 result;
void main() {
    float deviation = values[1].x;
    vec4 sum = texture(picture, minnow_texel);
    float total = 1.0;
    int reach = int(ceil(3.0 * deviation));
    for (int i = 1; i <= reach; i++) {
        float weight = exp(-0.5 * float(i * i) / (deviation * deviation));
        vec2 step = float(i) * values[0].xy;
        sum += weight * (texture(picture, minnow_texel + step) + texture(picture, minnow_texel - step));
        total += 2.0 * weight;
    }
    result = sum / total;
}
)";

} // namespace minnow::gpu
