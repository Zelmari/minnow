#include "ui/parts.hpp"
#include "ui/tree.hpp"

#include <algorithm>
#include <cmath>

// What only the GPU can draw: shaders, blur, and windows that are shown live.
namespace minnow::ui {
namespace {

bool contains(const paint::Area &outer, const paint::Area &inner) noexcept {
    return intersection(outer, inner) == inner;
}

} // namespace

// What it needs the GPU for, also if it is in State::fallback because of that.
std::optional<gpu::Feature> Tree::need(const Node &node) const noexcept {
    const unsigned states =
        (node.states_ | 1U << running) & ~(1U << static_cast<unsigned>(State::fallback));
    if (node.type_ == Type::shader && !node.resolved(Prop::code, states).text().empty()) {
        return gpu::Feature::shader;
    }
    if (node.type_ == Type::image && is_live(node.resolved(Prop::source, states).text())) {
        return gpu::Feature::live_window;
    }
    if (node.resolved(Prop::blur, states).number() > 0) {
        return gpu::Feature::blur;
    }
    return std::nullopt;
}

void Tree::refresh_fallback() {
    std::vector<Handle> nodes; // hiding one can destroy others
    nodes.reserve(special_.size());
    for (const Node *node : special_) {
        nodes.push_back(node->handle());
    }
    for (const Handle handle : nodes) {
        if (Node *node = context_.find(handle)) {
            const auto feature = need(*node);
            const bool possible = gpu_available_ && !node->has(flag::failed) &&
                                  (feature != gpu::Feature::live_window || context_.live_windows());
            node->set_state(State::fallback, feature && !possible);
        }
    }
}

// The last step of a frame, once everything has its place.
void Tree::refresh_effects(Time now) {
    needs_gpu_ = false;
    move_time_.reset();
    for (Node *node : special_) {
        if (!node->has(flag::placed) || node->has_state(State::fallback) || !need(*node)) {
            continue;
        }
        needs_gpu_ = true;
        if (node->type_ != Type::shader || context_.reduced_motion()) {
            continue;
        }
        auto &part = node->part<ShaderPart>();
        const paint::Area seen = intersection(node->box_, clip_around(*node));
        if (!part.moves || empty(seen)) {
            continue;
        }
        const float rate = node->get(Prop::frame_rate).number();
        const Time next =
            rate > 0 ? part.drawn + std::chrono::duration_cast<Clock::duration>(
                                        std::chrono::duration<float>(1 / std::fmax(rate, 0.001F)))
                     : now;
        if (now >= next) {
            add_damage(seen);
            part.drawn = now;
        }
        if (rate <= 0) {
            frame_requested_ = true;
        } else {
            const Time due = now >= next ? now + (next - part.drawn) : next;
            move_time_ = move_time_ ? std::min(*move_time_, due) : due;
        }
    }
    widen(pending_);
    refresh_timer();
}

// All pixels that the blur behind an element depends on.
paint::Area Tree::blurred_area(const Node &node) const noexcept {
    const float deviation = node.get(Prop::blur).number() * scale_;
    if (!node.has(flag::placed) || node.has_state(State::fallback) || !(deviation > 0)) {
        return {};
    }
    const int reach = paint::blur_reach(deviation);
    const paint::Area &box = node.box_;
    return intersection(
        {box.x - reach, box.y - reach, box.width + 2 * reach, box.height + 2 * reach},
        {0, 0, width_, height_});
}

// Blur can only be drawn again together with everything it depends on.
void Tree::widen(Damage &damage) const {
    for (bool again = true; again;) {
        again = false;
        for (const Node *node : special_) {
            const paint::Area needed = blurred_area(*node);
            for (const paint::Area &area : damage.areas()) {
                if (!empty(intersection(area, needed)) && !contains(area, needed)) {
                    damage.add(bounds(area, needed));
                    again = true;
                    break; // the list has changed
                }
            }
        }
    }
}

void Tree::paint_shader(Node &node, float opacity) {
    const std::string_view code = node.get(Prop::code).text();
    if (effects_ == nullptr || code.empty() || node.has_state(State::fallback)) {
        return;
    }
    auto &part = node.part<ShaderPart>();
    if (part.start == Time()) {
        part.start = now_;
    }
    const double passed = std::chrono::duration<double>(now_ - part.start).count();
    const double period = node.get(Prop::period).number();
    const Effects::Shader shader{
        .code = code,
        .inputs = node.get(Prop::inputs).inputs(),
        .time = context_.reduced_motion() ? 0 : static_cast<float>(std::fmod(passed, period)),
        .opacity = opacity};
    const auto drawn = effects_->shader(node, to_rect(node.box_), corners(node), shader);
    if (drawn == Effects::Drawn::broken) {
        node.flags_ |= flag::failed;
    }
    const bool moves = drawn == Effects::Drawn::moving;
    if (drawn == Effects::Drawn::broken || (moves && !part.moves && !context_.reduced_motion())) {
        part.drawn = now_;
        request_frame(); // which finds out what to do
    }
    part.moves = moves;
}

void Tree::set_gpu(bool available) {
    if (std::exchange(gpu_available_, available) != available) {
        request_frame();
    }
}

std::vector<gpu::Reason> Tree::gpu_reasons() const {
    std::vector<gpu::Reason> reasons;
    for (const Node *node : special_) {
        const auto feature = need(*node);
        if (feature && node->has(flag::placed) && !node->has_state(State::fallback)) {
            gpu::Reason reason{*feature, std::string(node->get(Prop::place).text())};
            if (!std::ranges::contains(reasons, reason)) {
                reasons.push_back(std::move(reason));
            }
        }
    }
    return reasons;
}

void Context::live_changed(Handle element) {
    if (Node *node = find(element); node != nullptr && node->tree_ != nullptr) {
        node->tree_->damage(*node);
        node->tree_->request_frame();
    }
}

} // namespace minnow::ui
