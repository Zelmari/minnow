#include "ui/parts.hpp"
#include "ui/tree.hpp"

#include <algorithm>
#include <cmath>
#include <string_view>
#include <vector>

namespace minnow::ui {
namespace {

paint::Color faded(paint::Color color, float opacity) noexcept {
    color.alpha = static_cast<std::uint8_t>(
        std::lround(static_cast<float>(color.alpha) * std::clamp(opacity, 0.F, 1.F)));
    return color;
}

paint::Rect shrunk(const paint::Rect &rect, const paint::Edges &by) noexcept {
    return {rect.x + by.left, rect.y + by.top, std::fmax(rect.width - by.left - by.right, 0.F),
            std::fmax(rect.height - by.top - by.bottom, 0.F)};
}

paint::Corners inner_corners(const paint::Corners &corners, const paint::Edges &by) noexcept {
    const auto less = [](float radius, float a, float b) {
        return std::fmax(radius - std::fmax(a, b), 0.F);
    };
    return {less(corners.top_left, by.top, by.left), less(corners.top_right, by.top, by.right),
            less(corners.bottom_right, by.bottom, by.right),
            less(corners.bottom_left, by.bottom, by.left)};
}

paint::Corners round(const paint::Rect &rect) noexcept {
    const float radius = std::fmin(rect.width, rect.height) / 2;
    return {radius, radius, radius, radius};
}

// The corners of a knob or a handle. Without a number, its ends are half circles.
paint::Corners rounded(const paint::Rect &rect, const Value &radius, float scale) noexcept {
    const float most = std::fmin(rect.width, rect.height) / 2;
    const float size =
        radius.kind() == Value::Kind::number ? std::fmin(radius.number() * scale, most) : most;
    return {size, size, size, size};
}

// How far along a bar is, from 0 to 1.
float fraction(const Node &node) noexcept {
    const float low = node.get(Prop::min).number();
    const float high = node.get(Prop::max).number();
    const float value = (node.get(Prop::value).number() - low) / (high - low);
    return std::isfinite(value) ? std::clamp(value, 0.F, 1.F) : 0;
}

bool has_fill(const paint::Fill &fill) noexcept {
    return fill.kind != paint::Fill::Kind::none;
}

paint::Fill solid(paint::Color color) noexcept {
    return {.kind = color.alpha != 0 ? paint::Fill::Kind::solid : paint::Fill::Kind::none,
            .color = color,
            .angle = 0,
            .stops = {}};
}

// Whether the first line starts on the right. Texts without any letter from a
// script that does, which is nearly all, need no closer look.
bool starts_right(std::string_view text, const text::Layout &layout) {
    const bool possible = std::ranges::any_of(
        text, [](char byte) { return static_cast<unsigned char>(byte) >= 0xd6; });
    return possible && layout.caret(0).x > 0;
}

// Draws nothing, but remembers where something would have been drawn.
class Ink final : public paint::Canvas {
  public:
    paint::Area area;

    void push_clip(const paint::Rect & /*rect*/, const paint::Corners & /*corners*/) override {}
    void push_opacity(const paint::Rect & /*bounds*/, float /*opacity*/) override {}
    void pop() override {}
    void clear(const paint::Area & /*area*/, paint::Color /*color*/) override {}
    void box(const paint::Rect &rect, const paint::Corners & /*corners*/,
             const paint::Fill & /*fill*/) override {
        add(rect, 0);
    }
    void border(const paint::Rect &rect, const paint::Corners & /*corners*/,
                const paint::Border & /*border*/) override {
        add(rect, 0);
    }
    void shadow(const paint::Rect & /*rect*/, const paint::Corners & /*corners*/,
                const paint::Shadow & /*shadow*/) override {}
    void glyphs(std::span<const paint::PlacedGlyph> glyphs, paint::Color /*color*/) override {
        for (const paint::PlacedGlyph &glyph : glyphs) {
            area = bounds(area, {glyph.x, glyph.y, glyph.image->width, glyph.image->height});
        }
    }
    void image(const paint::Image & /*image*/, const paint::Rect &rect,
               const paint::Corners & /*corners*/, float /*opacity*/,
               const paint::Color * /*tint*/) override {
        add(rect, 0);
    }
    void line(std::span<const paint::Point> points, float width, paint::Color /*color*/) override {
        for (const paint::Point &point : points) {
            add({point.x, point.y, 0, 0}, width / 2 + 1);
        }
    }
    void area_below(std::span<const paint::Point> points, float base,
                    const paint::Fill & /*fill*/) override {
        for (const paint::Point &point : points) {
            add({point.x, std::fmin(point.y, base), 0, std::abs(point.y - base)}, 1);
        }
    }
    void arc(paint::Point center, float radius, float width, float /*from*/, float /*sweep*/,
             bool /*round_ends*/, paint::Color /*color*/) override {
        add({center.x, center.y, 0, 0}, radius + width / 2 + 1);
    }

  private:
    void add(const paint::Rect &rect, float more) {
        const int left = to_pixel(std::floor(rect.x - more));
        const int top = to_pixel(std::floor(rect.y - more));
        area = bounds(area, {left, top, to_pixel(std::ceil(rect.x + rect.width + more)) - left,
                             to_pixel(std::ceil(rect.y + rect.height + more)) - top});
    }
};

} // namespace

// Real pixels. If two corners do not fit next to each other, all of them get
// smaller by the same factor, as in CSS.
paint::Corners Tree::corners(const Node &node) const noexcept {
    paint::Corners corners = node.get(Prop::radius).corners();
    const auto width = static_cast<float>(node.box_.width) / scale_;
    const auto height = static_cast<float>(node.box_.height) / scale_;
    float factor = 1;
    const auto fit = [&](float room, float a, float b) {
        if (a + b > room) {
            factor = std::fmin(factor, room / (a + b));
        }
    };
    fit(width, corners.top_left, corners.top_right);
    fit(width, corners.bottom_left, corners.bottom_right);
    fit(height, corners.top_left, corners.bottom_left);
    fit(height, corners.top_right, corners.bottom_right);
    factor *= scale_;
    return {corners.top_left * factor, corners.top_right * factor, corners.bottom_right * factor,
            corners.bottom_left * factor};
}

void Tree::paint(paint::Canvas &canvas, std::span<const paint::Area> areas, Effects *effects) {
    if (!shown_) {
        return;
    }
    effects_ = effects;
    // Also clears the areas if a handler has just hidden everything.
    for (const paint::Area &wanted : areas) {
        const paint::Area area = intersection(wanted, {0, 0, width_, height_});
        if (empty(area)) {
            continue;
        }
        canvas.push_clip(to_rect(area), {});
        canvas.clear(area, {0, 0, 0, 0});
        paint_node(canvas, *root_, area);
        canvas.pop();
    }
    effects_ = nullptr;
}

void Tree::paint_node(paint::Canvas &canvas, Node &node, const paint::Area &area) {
    if (!node.has(flag::placed)) {
        return;
    }
    const float opacity = node.get(Prop::opacity).number();
    if (opacity <= 0) {
        return;
    }
    const bool clips =
        is_scroller(node.type_) || node.get(Prop::overflow).choice<Overflow>() == Overflow::hidden;
    const bool visible = !empty(intersection(drawn_area(node), area));
    if (!visible && (clips || node.children_.empty())) {
        return;
    }
    // One thing drawn alone can fade by itself, which is much cheaper.
    const bool plain = !node.get(Prop::background) && !node.get(Prop::shadow) &&
                       node.get(Prop::border_width).number() == 0 &&
                       node.get(Prop::border_width).kind() == Value::Kind::number;
    const bool alone =
        plain && node.children_.empty() && node.get(Prop::text).parts().empty() &&
        (node.type_ == Type::text || node.type_ == Type::icon || node.type_ == Type::image ||
         node.type_ == Type::separator || node.type_ == Type::shader);
    const bool group = opacity < 1 && !alone;
    const float blur = node.get(Prop::blur).number() * scale_;
    if (effects_ != nullptr && visible && blur > 0 && !node.has_state(State::fallback)) {
        // Before the group, in which there is nothing to blur yet. While the
        // element fades, there is less of it.
        effects_->blur(to_rect(node.box_), corners(node), blur * opacity);
    }
    if (group) {
        const paint::Area bounds = intersection(extent(node), area);
        if (empty(bounds)) {
            return;
        }
        canvas.push_opacity(to_rect(bounds), opacity);
    }
    if (visible) {
        paint_box(canvas, node);
        paint_content(canvas, node, alone ? opacity : 1);
    }
    if (!node.children_.empty()) {
        paint::Area inner = area;
        if (clips) {
            const paint::Edges line = borders(node);
            const paint::Rect inside = shrunk(to_rect(node.box_), line);
            inner = intersection(area, node.box_);
            canvas.push_clip(inside, inner_corners(corners(node), line));
        }
        for (const NodePtr &child : node.children_) {
            paint_node(canvas, *child, inner);
        }
        if (clips) {
            canvas.pop();
        }
    }
    if (visible && is_scroller(node.type_)) {
        if (const paint::Rect thumb = scroll_thumb(node); thumb.width > 0) {
            canvas.box(thumb, rounded(thumb, node.get(Prop::scrollbar_radius), scale_),
                       node.get(Prop::scrollbar_color).fill());
        }
    }
    if (visible) {
        paint_ring(canvas, node);
    }
    if (group) {
        canvas.pop();
    }
}

// Keyboard users have to see where they are, so there is a ring unless the config
// says how a focused element looks.
float Tree::ring_width(const Node &node) const noexcept {
    if (!node.has_state(State::focused)) {
        return 0;
    }
    if (node.configured(Prop::focus_width, node.states_) == nullptr &&
        node.has_values_for(State::focused)) {
        return 0;
    }
    return node.get(Prop::focus_width).number();
}

float Tree::ring_reach(float width, float offset) const noexcept {
    return std::round((width + offset) * scale_);
}

void Tree::paint_ring(paint::Canvas &canvas, const Node &node) {
    const float width = ring_width(node);
    if (width <= 0) {
        return;
    }
    const float reach = ring_reach(width, node.get(Prop::focus_offset).number());
    const paint::Rect box = shrunk(to_rect(node.box_), {-reach, -reach, -reach, -reach});
    if (box.width <= 0 || box.height <= 0) {
        return;
    }
    paint::Corners round = corners(node);
    for (float *corner :
         {&round.top_left, &round.top_right, &round.bottom_right, &round.bottom_left}) {
        *corner = *corner > 0 ? std::fmax(*corner + reach, 0.F) : 0;
    }
    const float line = border(width);
    canvas.border(box, round, {{line, line, line, line}, node.get(Prop::focus_color).color()});
}

// Shadows, background and border.
void Tree::paint_box(paint::Canvas &canvas, const Node &node) {
    const auto shadows = node.get(Prop::shadow).shadows();
    const paint::Fill background = node.get(Prop::background).fill();
    const paint::Edges line = borders(node);
    const bool lines = line.top + line.right + line.bottom + line.left > 0;
    if (shadows.empty() && !has_fill(background) && !lines) {
        return;
    }
    const paint::Rect box = to_rect(node.box_);
    const paint::Corners corners = this->corners(node);
    const auto draw_shadows = [&](bool inside) {
        for (std::size_t i = shadows.size(); i-- != 0;) {
            paint::Shadow shadow = shadows[i];
            if (shadow.inside == inside && shadow.color.alpha != 0) {
                shadow.x *= scale_;
                shadow.y *= scale_;
                shadow.blur *= scale_;
                shadow.spread *= scale_;
                inside ? canvas.shadow(shrunk(box, line), inner_corners(corners, line), shadow)
                       : canvas.shadow(box, corners, shadow);
            }
        }
    };
    draw_shadows(false);
    if (has_fill(background)) {
        canvas.box(box, corners, background);
    }
    draw_shadows(true);
    if (lines) {
        const Value &color = node.get(Prop::border_color);
        canvas.border(box, corners, {line, color ? color.color() : node.get(Prop::color).color()});
    }
}

void Tree::paint_content(paint::Canvas &canvas, Node &node, float opacity) {
    const paint::Color color = faded(node.get(Prop::color).color(), opacity);
    const Value &filled = node.get(Prop::fill_color);
    const paint::Fill fill = filled ? filled.fill() : solid(color);
    switch (node.type_) {
    case Type::text:
    case Type::button:
        paint_text(canvas, node, color);
        break;
    case Type::icon:
    case Type::image:
        paint_picture(canvas, node, opacity);
        break;
    case Type::separator:
        if (!node.get(Prop::background)) {
            canvas.box(to_rect(node.box_), corners(node), solid(color));
        }
        break;
    case Type::progress:
    case Type::slider: {
        const Bar shape = bar(node);
        const bool pill = node.get(Prop::radius).kind() == Value::Kind::automatic;
        const auto draw = [&](const paint::Rect &rect, const paint::Fill &with) {
            if (rect.width > 0 && rect.height > 0 && has_fill(with)) {
                canvas.box(rect, pill ? round(rect) : corners(node), with);
            }
        };
        draw(shape.track, node.get(Prop::track_color).fill());
        draw(shape.fill, fill);
        if (shape.knob.width > 0) {
            canvas.box(shape.knob, rounded(shape.knob, node.get(Prop::knob_radius), scale_),
                       node.get(Prop::knob_color).fill());
        }
        break;
    }
    case Type::switch_: {
        const Value &checked = node.get(Prop::checked);
        // Runs from 0 to 1 during a transition.
        const float on = checked.kind() == Value::Kind::number ? checked.number()
                                                               : (checked.boolean() ? 1.F : 0.F);
        const paint::Rect box = to_rect(node.box_);
        const paint::Corners ends =
            node.get(Prop::radius).kind() == Value::Kind::automatic ? round(box) : corners(node);
        canvas.box(box, ends, node.get(Prop::track_color).fill());
        if (on > 0) {
            if (on < 1) {
                canvas.push_opacity(box, on);
            }
            canvas.box(box, ends, fill);
            if (on < 1) {
                canvas.pop();
            }
        }
        const float inset = std::round(node.get(Prop::knob_margin).number() * scale_);
        const float size = std::fmax(std::fmin(box.width, box.height) - 2 * inset, 0.F);
        const float travel = std::fmax(box.width - 2 * inset - size, 0.F);
        const paint::Rect knob{std::round(box.x + inset + travel * on),
                               std::round(box.y + (box.height - size) / 2), size, size};
        canvas.box(knob, rounded(knob, node.get(Prop::knob_radius), scale_),
                   node.get(Prop::knob_color).fill());
        break;
    }
    case Type::ring: {
        const paint::Rect box = content_box(node);
        const float width = node.get(Prop::thickness).number() * scale_;
        const float radius = (std::fmin(box.width, box.height) - width) / 2;
        if (radius <= 0 || width <= 0) {
            break;
        }
        const paint::Point center{box.x + box.width / 2, box.y + box.height / 2};
        const float from = node.get(Prop::start_angle).number();
        const float sweep = node.get(Prop::sweep_angle).number();
        const bool ends = node.get(Prop::round_ends).boolean();
        if (const paint::Color track = node.get(Prop::track_color).color(); track.alpha != 0) {
            canvas.arc(center, radius, width, from, sweep, ends, track);
        }
        if (const float part = fraction(node); part > 0) {
            canvas.arc(center, radius, width, from, sweep * part, ends,
                       filled ? filled.color() : color);
        }
        break;
    }
    case Type::graph:
        paint_graph(canvas, node, color);
        break;
    case Type::entry:
        paint_entry(canvas, node);
        break;
    case Type::shader:
        paint_shader(node, opacity);
        break;
    default:
        break;
    }
}

void Tree::paint_text(paint::Canvas &canvas, Node &node, paint::Color color) {
    // Parts can have a color of their own.
    if (!uses_text(node) || node.text().empty() ||
        (color.alpha == 0 && node.get(Prop::text).parts().empty())) {
        return;
    }
    const auto [layout, place] = place_text(node);
    layout->draw(canvas, place, color);
    node.part<TextPart>().drop_layout(node.text());
}

std::pair<text::Layout *, paint::Point> Tree::place_text(Node &node) {
    const paint::Rect box = text_box(node);
    // The layout measured it before anything was moved to whole pixels. Rounded
    // up, there is never less room than it counted on.
    const float width = std::ceil(box.width - 1.F / 64);
    const text::Align align = text_alignment(node);
    TextPart &part = measure_text(node, width);
    if (part.layout == nullptr) {
        part.layout = make_layout(node, part.limit);
    }
    if (part.limit != 0 && part.limit != width &&
        (align != text::Align::start || starts_right(node.text(), *part.layout))) {
        // The lines were aligned for another width.
        remember(part, make_layout(node, width), width);
    }
    text::Layout *layout = part.layout.get();
    float x = box.x;
    if (const float room = box.width - layout->width(); part.limit == 0 && room > 0) {
        if (align == text::Align::center) {
            x += room / 2;
        } else {
            const bool reversed = starts_right(node.text(), *layout);
            const bool right = align == text::Align::right ||
                               (align == text::Align::start && reversed) ||
                               (align == text::Align::end && !reversed);
            x += right ? room : 0;
        }
    }
    float y = box.y;
    if (node.type_ == Type::button) {
        const auto across = node.get(Prop::align).choice<Align>();
        const float spare = box.height - layout->height();
        y += across == Align::center ? spare / 2 : across == Align::end ? spare : 0;
    }
    return {layout, {std::round(x), std::round(y)}};
}

// Finds out where the letters are drawn, which can be outside of the element.
void Tree::find_ink(Node &node) {
    Ink ink;
    paint_text(ink, node, {0, 0, 0, 255});
    if (node.part_ == nullptr) {
        node.part_ = std::make_unique<TextPart>();
    }
    auto &text = node.part<TextPart>();
    text.drop_layout(node.text());
    text.ink = ink.area;
    text.ink.x -= node.box_.x;
    text.ink.y -= node.box_.y;
    text.ink_width = node.box_.width;
    text.ink_height = node.box_.height;
    text.ink_stale = false;
}

// Asks for the pixels in the size they are shown in.
void Tree::request_picture(Node &node) {
    auto &part = node.part<PicturePart>();
    const bool icon = node.type_ == Type::icon;
    const std::string_view source = node.get(icon ? Prop::name : Prop::source).text();
    if (context_.pictures_ == nullptr || source.empty() || is_live(source)) {
        part.picture.reset();
        part.next.reset();
        return;
    }
    Pictures::Request request{.source = source, .icon = icon, .scale = scale_};
    if (node.has(flag::placed)) {
        const paint::Rect box = content_box(node);
        request.width = static_cast<int>(std::lround(box.width / scale_));
        request.height = static_cast<int>(std::lround(box.height / scale_));
    } else {
        // Nothing is known yet but what the config says.
        const auto given = [&](Prop prop) {
            const Value &value = node.get(prop);
            return value.kind() == Value::Kind::number
                       ? static_cast<int>(std::lround(value.number()))
                       : 0;
        };
        request.width = given(icon ? Prop::size : Prop::width);
        request.height = given(icon ? Prop::size : Prop::height);
    }
    if (icon) {
        request.color = node.get(Prop::color).color();
    } else {
        request.fit = node.get(Prop::fit).choice<Fit>();
        request.refresh_every = node.get(Prop::refresh_every).number();
        request.window_pictures = &parts().window_pictures;
    }
    if (part.asked && part.width == request.width && part.height == request.height &&
        part.color == request.color && part.refresh_every == request.refresh_every) {
        return;
    }
    part.asked = true;
    part.width = request.width;
    part.height = request.height;
    part.color = request.color;
    part.refresh_every = request.refresh_every;
    auto picture = context_.pictures_->request(request, node.handle());
    if (part.picture == nullptr || (picture != nullptr && picture->image() != nullptr)) {
        part.picture = std::move(picture);
        part.next.reset();
    } else {
        part.next = std::move(picture);
    }
    check_window(node);
}

// Without a picture of the window, the fallback counts from the next frame on, until
// there is one.
void Tree::check_window(Node &node) {
    auto &part = node.part<PicturePart>();
    if (part.window != nullptr) {
        if (part.window->lost()) {
            return;
        }
        part.picture = std::move(part.window);
        part.next.reset();
        node.flags_ &= ~flag::failed;
        request_frame();
    } else if (part.picture != nullptr && part.picture->lost() &&
               is_still(node.get(Prop::source).text())) {
        part.window = std::move(part.picture);
        node.flags_ |= flag::failed;
        request_frame();
    }
}

std::pair<paint::Rect, bool> Tree::fit(const Node &node, int wide, int high) const noexcept {
    const paint::Rect box = content_box(node);
    const auto width = static_cast<float>(wide);
    const auto height = static_cast<float>(high);
    const Fit fit = node.type_ == Type::icon ? Fit::contain : node.get(Prop::fit).choice<Fit>();
    float across = box.width / width;
    float down = box.height / height;
    if (fit == Fit::contain) {
        across = down = std::fmin(across, down);
    } else if (fit == Fit::cover) {
        across = down = std::fmax(across, down);
    } else if (fit == Fit::none) {
        across = down = 1;
    }
    // One pixel more or less comes from rounding. Scaling it would only blur.
    if (std::abs(width * across - width) <= 1.5F && std::abs(height * down - height) <= 1.5F) {
        across = down = 1;
    }
    paint::Rect to{0, 0, width * across, height * down};
    to.x = std::round(box.x + (box.width - to.width) / 2);
    to.y = std::round(box.y + (box.height - to.height) / 2);
    return {to, to.x < box.x || to.y < box.y || to.x + to.width > box.x + box.width ||
                    to.y + to.height > box.y + box.height};
}

void Tree::paint_picture(paint::Canvas &canvas, Node &node, float opacity) {
    const paint::Rect box = content_box(node);
    if (box.width < 1 || box.height < 1) {
        return;
    }
    request_picture(node);
    const auto draw = [&](int width, int height, const auto &with) {
        const auto [to, outside] = fit(node, width, height);
        const paint::Corners round = corners(node);
        if (outside) {
            canvas.push_clip(box, round);
        }
        with(to, outside ? paint::Corners{} : round);
        if (outside) {
            canvas.pop();
        }
    };
    if (const std::string_view source = node.get(Prop::source).text(); is_live(source)) {
        if (effects_ == nullptr) {
            return;
        }
        const auto live = effects_->live(node, source.substr(live_prefix.size()));
        if (live.over) {
            node.flags_ |= flag::failed;
            request_frame(); // with the fallback
        } else if (live.picture != nullptr) {
            draw(live.width, live.height, [&](const paint::Rect &to, const paint::Corners &round) {
                effects_->live(live, to, round, opacity);
            });
        }
        return;
    }
    const auto &part = node.part<PicturePart>();
    const paint::Image *image = part.picture != nullptr ? part.picture->image() : nullptr;
    if (image == nullptr || image->width <= 0 || image->height <= 0) {
        return;
    }
    const paint::Color tint = node.get(Prop::color).color();
    draw(image->width, image->height, [&](const paint::Rect &to, const paint::Corners &round) {
        canvas.image(*image, to, round, opacity, part.picture->single_color() ? &tint : nullptr);
    });
}

void Tree::paint_graph(paint::Canvas &canvas, const Node &node, paint::Color color) {
    const auto values = node.get(Prop::points).numbers();
    const paint::Rect box = content_box(node);
    const float low = node.get(Prop::min).number();
    const float high = node.get(Prop::max).number();
    if (values.empty() || !(high > low) || box.width <= 0) {
        return;
    }
    const float width = node.get(Prop::thickness).number() * scale_;
    // Half of the line stays inside of the box at the top and bottom.
    const float height = std::fmax(box.height - width, 0.F);
    std::vector<paint::Point> points;
    points.reserve(values.size() + 1);
    const float step = values.size() > 1 ? box.width / static_cast<float>(values.size() - 1) : 0;
    for (std::size_t i = 0; i < values.size(); ++i) {
        const float part = std::clamp((values[i] - low) / (high - low), 0.F, 1.F);
        points.push_back(
            {box.x + step * static_cast<float>(i), box.y + width / 2 + height * (1 - part)});
    }
    if (points.size() == 1) {
        points.push_back({box.x + box.width, points.front().y});
    }
    canvas.push_clip(to_rect(node.box_), {});
    if (const Value &fill = node.get(Prop::fill_color)) {
        canvas.area_below(points, box.y + box.height, fill.fill());
    }
    if (width > 0 && color.alpha != 0) {
        canvas.line(points, width, color);
    }
    canvas.pop();
}

Tree::Bar Tree::bar(const Node &node) const noexcept {
    const paint::Rect box = content_box(node);
    const bool vertical = node.get(Prop::vertical).boolean();
    const float length = vertical ? box.height : box.width;
    const float room = vertical ? box.width : box.height;
    const float knob = node.type_ == Type::slider
                           ? std::fmin(std::round(node.get(Prop::knob_size).number() * scale_),
                                       std::fmin(room, length))
                           : 0;
    const float thick =
        std::fmin(std::fmax(std::round(node.get(Prop::thickness).number() * scale_), 1.F), room);
    // Rounding up must not move the end out of a length with half a pixel.
    const float most = std::fmax(length - knob, 0.F);
    const float along = std::fmin(std::round(most * fraction(node)), std::floor(most));
    const float filled = along + std::round(knob / 2);
    const float side = std::round((room - thick) / 2);
    const float knob_side = std::round((room - knob) / 2);
    if (vertical) {
        // Grows upwards.
        const float bottom = box.y + length;
        return {{box.x + side, box.y, thick, length},
                {box.x + side, bottom - filled, thick, filled},
                {box.x + knob_side, bottom - along - knob, knob, knob}};
    }
    return {{box.x, box.y + side, length, thick},
            {box.x, box.y + side, filled, thick},
            {box.x + along, box.y + knob_side, knob, knob}};
}

} // namespace minnow::ui
