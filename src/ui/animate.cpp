#include "ui/parts.hpp"
#include "ui/tree.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <optional>
#include <utility>
#include <vector>

namespace minnow::ui {
namespace {

using Kind = Value::Kind;

float mix(float from, float to, float t) noexcept {
    return from + (to - from) * t;
}

paint::Color mix(paint::Color from, paint::Color to, float t) noexcept {
    // Premultiplied, as in CSS, so a transparent color has no influence.
    const float alpha = std::clamp(mix(from.alpha, to.alpha, t), 0.F, 255.F);
    if (alpha <= 0) {
        return {to.red, to.green, to.blue, 0};
    }
    const auto channel = [&](std::uint8_t a, std::uint8_t b) {
        const float mixed = mix(static_cast<float>(a) * static_cast<float>(from.alpha),
                                static_cast<float>(b) * static_cast<float>(to.alpha), t) /
                            alpha;
        return static_cast<std::uint8_t>(std::lround(std::clamp(mixed, 0.F, 255.F)));
    };
    return {channel(from.red, to.red), channel(from.green, to.green), channel(from.blue, to.blue),
            static_cast<std::uint8_t>(std::lround(alpha))};
}

paint::Color transparent(paint::Color color) noexcept {
    color.alpha = 0;
    return color;
}

// Whether there is anything in between two values.
bool can_mix(const Value &from, const Value &to) noexcept {
    const Kind a = from.kind();
    const Kind b = to.kind();
    const auto four = [](Kind kind) {
        return kind == Kind::number || kind == Kind::edges || kind == Kind::corners;
    };
    if (a == Kind::none || b == Kind::none) {
        // Nothing is a transparent color or shadow.
        const Kind other = a == Kind::none ? b : a;
        return other == Kind::color || other == Kind::shadows;
    }
    if (a == Kind::gradient || b == Kind::gradient) {
        return a == b && from.fill().kind == to.fill().kind &&
               from.fill().stops.size() == to.fill().stops.size();
    }
    if (a == Kind::shadows || b == Kind::shadows) {
        return a == b && from.shadows().size() == to.shadows().size() &&
               std::ranges::equal(from.shadows(), to.shadows(), {}, &paint::Shadow::inside,
                                  &paint::Shadow::inside);
    }
    if (a == Kind::inputs && b == Kind::inputs) {
        return std::ranges::equal(
            from.inputs(), to.inputs(), [](const ShaderInput &one, const ShaderInput &other) {
                return one.name == other.name && one.is_color == other.is_color;
            });
    }
    return (a == b && (a == Kind::percent || a == Kind::color)) || (four(a) && four(b));
}

Value mix(const Value &from, const Value &to, float t) {
    const Kind kind = to.kind() == Kind::none ? from.kind() : to.kind();
    switch (kind) {
    case Kind::percent:
        return Value::percent(mix(from.number(), to.number(), t));
    case Kind::color: {
        const paint::Color a = from ? from.color() : transparent(to.color());
        const paint::Color b = to ? to.color() : transparent(from.color());
        return Value::color(mix(a, b, t));
    }
    case Kind::shadows: {
        const auto a = from.shadows();
        const auto b = to.shadows();
        std::vector<paint::Shadow> mixed(from ? a.begin() : b.begin(), from ? a.end() : b.end());
        for (std::size_t i = 0; i < mixed.size(); ++i) {
            if (!from || !to) {
                mixed[i].color = from ? mix(a[i].color, transparent(a[i].color), t)
                                      : mix(transparent(b[i].color), b[i].color, t);
                continue;
            }
            mixed[i].x = mix(a[i].x, b[i].x, t);
            mixed[i].y = mix(a[i].y, b[i].y, t);
            mixed[i].blur = std::fmax(mix(a[i].blur, b[i].blur, t), 0.F);
            mixed[i].spread = mix(a[i].spread, b[i].spread, t);
            mixed[i].color = mix(a[i].color, b[i].color, t);
        }
        return Value::shadows(mixed);
    }
    case Kind::gradient: {
        const paint::Fill a = from.fill();
        const paint::Fill b = to.fill();
        std::vector<paint::Stop> stops(b.stops.begin(), b.stops.end());
        for (std::size_t i = 0; i < stops.size(); ++i) {
            stops[i].position = mix(a.stops[i].position, b.stops[i].position, t);
            stops[i].color = mix(a.stops[i].color, b.stops[i].color, t);
        }
        return Value::gradient(b.kind, mix(a.angle, b.angle, t), stops);
    }
    case Kind::inputs: {
        const auto a = from.inputs();
        const auto b = to.inputs();
        std::vector<ShaderInput> mixed(b.begin(), b.end());
        for (std::size_t i = 0; i < mixed.size(); ++i) {
            mixed[i].number = mix(a[i].number, b[i].number, t);
            mixed[i].color = mix(a[i].color, b[i].color, t);
        }
        return Value::inputs(mixed);
    }
    default:
        break;
    }
    if (from.kind() == Kind::number && to.kind() == Kind::number) {
        return Value::number(mix(from.number(), to.number(), t));
    }
    if (from.kind() == Kind::corners || to.kind() == Kind::corners) {
        const paint::Corners a = from.corners();
        const paint::Corners b = to.corners();
        return Value::corners({mix(a.top_left, b.top_left, t), mix(a.top_right, b.top_right, t),
                               mix(a.bottom_right, b.bottom_right, t),
                               mix(a.bottom_left, b.bottom_left, t)});
    }
    const paint::Edges a = from.edges();
    const paint::Edges b = to.edges();
    return Value::edges({mix(a.top, b.top, t), mix(a.right, b.right, t), mix(a.bottom, b.bottom, t),
                         mix(a.left, b.left, t)});
}

Clock::duration seconds(float value) {
    return std::chrono::duration_cast<Clock::duration>(
        std::chrono::duration<float>(std::clamp(value, 0.F, 60.F)));
}

} // namespace

// One that names the property wins over one for all.
std::optional<Transition> transition_of(const Value &value, Prop prop, const Parts &parts) {
    if (value.kind() == Kind::number) {
        Transition all;
        all.duration = value.number();
        all.delay = parts.delay;
        all.easing = parts.easing;
        return all.duration > 0 ? std::optional(all) : std::nullopt;
    }
    std::optional<Transition> found;
    for (const Transition &transition : value.transitions()) {
        if (transition.all ? !found || found->all : transition.prop == prop) {
            found = transition;
        }
    }
    if (found && !(found->duration + found->delay > 0)) {
        found.reset();
    }
    return found;
}

// Starts a transition, or says no if the value should just change. A running
// one goes on from where it is.
bool Tree::animate(Node &node, Prop prop, const Value &from, const Value &to, bool always) {
    const auto old = std::ranges::find_if(animations_, [&](const Animation &animation) {
        return animation.node == &node && animation.prop == prop;
    });
    always |= node.has_state(State::leave);
    std::optional<Transition> transition;
    if (shown_ && (always || node.has(flag::placed)) && !context_.reduced_motion_ &&
        animatable(prop)) {
        transition = transition_of(node.target(Prop::transition), prop, parts());
        if (!transition && always) {
            transition =
                transition_of(node.target(node.has_state(State::leave) ? Prop::leave_transition
                                                                       : Prop::enter_transition),
                              prop, parts());
        }
    }
    const bool sizes = prop == Prop::width || prop == Prop::height;
    Value begin = from;
    Value end = to;
    bool find_end = false;
    if (transition && prop == Prop::checked) {
        // The knob of a switch slides from 0 to 1.
        const auto place = [](const Value &value) {
            return value.kind() == Kind::number ? value
                                                : Value::number(value.boolean() ? 1.F : 0.F);
        };
        begin = place(from);
        end = place(to);
    }
    if (transition && sizes) {
        if (from.kind() == Kind::automatic && node.has(flag::placed)) {
            const int size = prop == Prop::width ? node.box_.width : node.box_.height;
            begin = Value::number(static_cast<float>(size) / scale_);
        }
        if (to.kind() == Kind::automatic && begin.kind() == Kind::number) {
            find_end = true;
            end = begin;
        }
    }
    if (!transition || (!find_end && begin == end) || !can_mix(begin, end)) {
        if (old != animations_.end()) {
            animations_.erase(old);
            node.discard(prop, running);
            refresh_animated(node);
        }
        return false;
    }
    Animation animation{.node = &node,
                        .from = begin,
                        .to = end,
                        .start = Time() + seconds(transition->delay),
                        .duration = std::fmax(transition->duration, 1e-3F),
                        .easing = transition->easing,
                        .prop = prop,
                        .find_end = find_end};
    if (old != animations_.end()) {
        *old = std::move(animation);
    } else {
        animations_.push_back(std::move(animation));
    }
    node.store(prop, running, std::move(begin));
    node.flags_ |= flag::animated;
    if (prop == Prop::blur) {
        node.refresh_gpu();
    }
    if (find_end) {
        mark(node, flag::style, flag::inside);
    }
    request_frame();
    return true;
}

void Tree::refresh_animated(Node &node) noexcept {
    if (std::ranges::none_of(animations_,
                             [&](const Animation &animation) { return animation.node == &node; })) {
        node.flags_ &= ~flag::animated;
    }
}

// Moves everything on to the time of this frame.
void Tree::advance(Time now) {
    std::vector<Node *> finished;
    for (std::size_t i = 0; i < animations_.size();) {
        Animation &animation = animations_[i];
        Node &node = *animation.node;
        const Prop prop = animation.prop;
        if (!animation.started) {
            // Time starts with the first frame, so none of it is missed.
            animation.start = now + (animation.start - Time());
            animation.started = true;
        }
        const float t =
            std::chrono::duration<float>(now - animation.start).count() / animation.duration;
        if (t >= 1 || context_.reduced_motion_) {
            const Value before = node.get(prop);
            node.discard(prop, running);
            animations_.erase(animations_.begin() + static_cast<std::ptrdiff_t>(i));
            if (!(node.get(prop) == before)) {
                invalidate(node, prop, before);
            }
            finished.push_back(&node);
            continue;
        }
        if (t > 0) {
            // Some curves go too far on purpose, but not every property can.
            Value value = mix(animation.from, animation.to, animation.easing.at(t));
            if (const Value before = node.get(prop);
                tidy(info(prop), value) && !(before == value)) {
                node.store(prop, running, std::move(value));
                invalidate(node, prop, before);
            }
        }
        ++i;
    }
    for (Node *node : finished) {
        refresh_animated(*node);
        if (node->has(flag::special)) {
            node->refresh_gpu();
        }
    }
    // Nodes that have finished fading out. Each one can take others with it.
    for (std::size_t i = 0; i < leaving_.size();) {
        Node &node = *leaving_[i];
        if (node.has(flag::animated)) {
            ++i;
            continue;
        }
        leaving_.erase(leaving_.begin() + static_cast<std::ptrdiff_t>(i));
        if (node.gone()) {
            damage_everything(node);
            node.parent_->erase(node);
            i = 0;
        } else if (node.has(flag::hiding)) {
            hide_now(node);
            i = 0;
        }
    }
    if (animations_.empty()) {
        animations_ = {};
    }
}

// Jumps to the end.
void Tree::stop_animations(Node &node, bool below) {
    if (node.has(flag::animated)) {
        std::erase_if(animations_, [&](const Animation &animation) {
            if (animation.node != &node) {
                return false;
            }
            node.discard(animation.prop, running);
            return true;
        });
        node.flags_ &= ~flag::animated;
    }
    if (below) {
        for (const NodePtr &child : node.children_) {
            stop_animations(*child, true);
        }
    }
}

void Tree::start_enter(Node &node) {
    node.flags_ |= flag::entered;
    std::vector<Value> starts;
    node.each_value([&](const Value &value) {
        if (value.state_ == static_cast<std::uint8_t>(State::enter) &&
            info(value.prop_).accepts(node.type_)) {
            std::erase_if(starts, [&](const Value &other) { return other.prop_ == value.prop_; });
            starts.push_back(value);
        }
    });
    for (const Value &start : starts) {
        const Value end = node.target(start.prop_);
        animate(node, start.prop_, start, end, true);
    }
}

// Returns false if there is nothing to see, so the node can go right away.
bool Tree::start_leave(Node &node) {
    if (context_.reduced_motion_ || !shown_ || !node.has(flag::placed)) {
        return false;
    }
    if (!node.has_values_for(State::leave)) {
        return false;
    }
    node.set_state(State::leave, true);
    if (!node.has(flag::animated)) {
        return false;
    }
    if (std::ranges::find(leaving_, &node) == leaving_.end()) {
        leaving_.push_back(&node);
    }
    return true;
}

} // namespace minnow::ui
