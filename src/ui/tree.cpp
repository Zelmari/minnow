#include "ui/tree.hpp"

#include "ui/parts.hpp"

#include <algorithm>
#include <cmath>
#include <utility>

namespace minnow::ui {

namespace {

// A box together with its shadows.
paint::Area with_shadows(const paint::Area &box, std::span<const paint::Shadow> shadows,
                         float scale) noexcept {
    paint::Area area = box;
    for (const paint::Shadow &shadow : shadows) {
        if (shadow.inside) {
            continue;
        }
        const float reach = (shadow.blur * 1.5F + shadow.spread) * scale + 1;
        const float left = static_cast<float>(box.x) + shadow.x * scale - reach;
        const float top = static_cast<float>(box.y) + shadow.y * scale - reach;
        const float right = static_cast<float>(box.x + box.width) + shadow.x * scale + reach;
        const float bottom = static_cast<float>(box.y + box.height) + shadow.y * scale + reach;
        const int x = to_pixel(std::floor(left));
        const int y = to_pixel(std::floor(top));
        area =
            bounds(area, {x, y, to_pixel(std::ceil(right)) - x, to_pixel(std::ceil(bottom)) - y});
    }
    return area;
}

} // namespace

// --- Context ---

Context::Context(text::Engine &text, Pictures *pictures)
    : text_(text), pictures_(pictures), slots_(1), yoga_config_(YGConfigNew()) {
    YGConfigSetUseWebDefaults(yoga_config_, true);
    // Positions are rounded in Tree::place(), where all of them are known.
    YGConfigSetPointScaleFactor(yoga_config_, 0);
}

Context::~Context() {
    YGConfigFree(yoga_config_);
}

Node *Context::find(Handle handle) const noexcept {
    return handle.slot < slots_.size() && slots_[handle.slot].generation == handle.generation
               ? slots_[handle.slot].node
               : nullptr;
}

std::uint32_t Context::take_slot(Node &node) {
    std::uint32_t slot = free_;
    if (slot != 0) {
        free_ = slots_[slot].next_free;
    } else {
        slot = static_cast<std::uint32_t>(slots_.size());
        slots_.emplace_back();
    }
    slots_[slot].node = &node;
    ++count_;
    return slot;
}

void Context::free_slot(std::uint32_t slot) noexcept {
    Slot &freed = slots_[slot];
    freed.node = nullptr;
    --count_;
    // A slot whose generations have run out is never used again.
    if (++freed.generation != 0) {
        freed.next_free = free_;
        free_ = slot;
    }
}

void Context::set_reduced_motion(bool on) {
    reduced_motion_ = on;
    if (on) {
        // The next frame jumps to the end of everything that moves.
        for (Tree *tree : trees_) {
            if (!tree->animations_.empty() || !tree->scrolling_.empty()) {
                tree->request_frame();
            }
        }
    } else {
        for (Tree *tree : trees_) {
            if (tree->needs_gpu_) {
                tree->request_frame(); // shaders go on
            }
        }
    }
}

void Context::picture_changed(Handle element) {
    Node *node = find(element);
    if (node == nullptr || node->tree_ == nullptr ||
        (node->type_ != Type::icon && node->type_ != Type::image)) {
        return;
    }
    Tree &tree = *node->tree_;
    auto &part = node->part<PicturePart>();
    // The old one may be a window that has changed meanwhile.
    if (part.next != nullptr && (part.next->image() != nullptr || part.next->lost())) {
        part.picture = std::move(part.next);
    }
    tree.damage(*node);
    if (node->type_ == Type::image) {
        // A picture without a size of its own in the config only knows it now.
        tree.mark(*node, flag::style, flag::inside);
        tree.check_window(*node);
    }
    tree.request_frame();
}

void Context::fonts_changed() {
    for (Tree *tree : trees_) {
        tree->invalidate(tree->root(), Prop::font, Value());
    }
}

// --- Tree ---

Tree::Tree(Context &context, Host &host)
    : context_(context), host_(host), root_(context.create(Type::column)) {
    root_->enter_tree(this);
    context_.trees_.push_back(this);
}

Tree::~Tree() {
    shown_ = false;
    animations_.clear();
    root_.reset();
    std::erase(context_.trees_, this);
}

void Tree::use(std::shared_ptr<const Defaults> defaults, std::optional<Surface> surface) {
    defaults_ = std::move(defaults);
    surface_ = surface;
    const auto refresh = [](const auto &self, Node &node) -> void {
        node.refresh_input();
        node.refresh_gpu();
        for (const NodePtr &child : node.children_) {
            self(self, *child);
        }
    };
    refresh(refresh, *root_);
    sync_everything(*root_);
    content_known_ = false;
    resized_ = true;
    tooltip_stale_ = true;
    pending_.add({0, 0, width_, height_});
    request_frame();
}

Node *Tree::focused() const noexcept {
    return context_.find(focus_);
}

void Tree::request_frame() {
    if (!shown_ || frame_requested_) {
        return;
    }
    frame_requested_ = true;
    // During an update the answer is already on its way.
    if (!updating_) {
        host_.request_frame();
    }
}

void Tree::resize(int width, int height, float scale, const paint::Edges &around) {
    width = std::clamp(width, 0, 32768);
    height = std::clamp(height, 0, 32768);
    scale = std::isfinite(scale) ? std::clamp(scale, 0.25F, 16.F) : 1.F;
    if (width == width_ && height == height_ && scale == scale_ && around == around_) {
        return;
    }
    around_ = around;
    if (scale != scale_) {
        scale_ = scale;
        // Every size and every font is another number of pixels now.
        sync_everything(*root_);
        if (width_ != 0) {
            pending_.add({0, 0, width_, height_});
        }
    }
    width_ = width;
    height_ = height;
    resized_ = true;
    pending_.add({0, 0, width_, height_});
    request_frame();
}

// Everything about the layout is looked at again.
void Tree::sync_everything(Node &node) noexcept {
    node.flags_ |= flag::to_sync | flag::moved | flag::moved_inside;
    for (const NodePtr &child : node.children_) {
        sync_everything(*child);
    }
}

void Tree::show() {
    if (shown_) {
        if (closing_) {
            closing_ = false;
            std::erase(leaving_, root_.get());
            root_->set_state(State::leave, false);
        }
        return;
    }
    shown_ = true;
    closing_ = false;
    resized_ = true;
    autofocus_ = true;
    if (root_->yoga_ != nullptr) {
        sync_everything(*root_);
    }
    pending_.clear();
    pending_.add({0, 0, width_, height_});
    request_frame();
}

void Tree::hide() {
    if (!shown_) {
        return;
    }
    cancel_press();
    set_hover(nullptr);
    set_focus(nullptr, false);
    refresh_tooltip();
    // Whatever was moving is where it was going now.
    stop_animations(*root_, true);
    end_scrolling(*root_);
    root_->set_state(State::leave, false);
    forget_layout(*root_);
    shown_ = false;
    // What was fading out must not be there when the window is shown again.
    // Each one can take others with it, which forget() takes off the list.
    while (!leaving_.empty()) {
        Node &node = *leaving_.back();
        leaving_.pop_back();
        if (node.gone()) {
            node.parent_->erase(node);
        } else if (node.has(flag::hiding)) {
            hide_now(node);
        }
    }
    closing_ = false;
    frame_requested_ = false;
    pointer_inside_ = false;
    animations_ = {};
    move_time_.reset();
    needs_gpu_ = false;
    pending_.clear();
    damage_.clear();
    refresh_timer();
    run_ended();
}

void Tree::close() {
    if (!shown_ || closing_) {
        return;
    }
    closing_ = true;
    cancel_press();
    set_hover(nullptr);
    refresh_tooltip();
    set_focus(nullptr, false);
    if (!start_leave(*root_)) {
        closing_ = false;
        host_.closed();
    }
}

const Damage &Tree::update(Time now) {
    damage_.clear();
    frame_requested_ = false;
    if (!shown_) {
        return damage_;
    }
    now_ = now;
    updating_ = true;
    bool closed = false;
    // Things that move under the pointer can run handlers, which can change the
    // tree again. A few rounds are enough for everything that ever settles.
    const auto unfinished = [&] {
        return root_->has(flag::to_sync | flag::moved | flag::moved_inside) || hover_stale_ ||
               autofocus_ || !ended_.empty();
    };
    for (int round = 0; round < 4; ++round) {
        run_ended();
        advance(now);
        advance_scrolling(now);
        refresh_fallback();
        arrange();
        use_autofocus();
        follow_hover();
        closed = closing_ && !root_->has(flag::animated);
        // Rows of lists and what is under the pointer now can need the GPU as well.
        if (!refresh_fallback() && !unfinished()) {
            break;
        }
    }
    refresh_text_input();
    // Whatever else was asked for on the way is part of this frame.
    frame_requested_ = unfinished() || !animations_.empty() || !scrolling_.empty();
    refresh_effects(now);
    std::swap(damage_, pending_);
    pending_.clear();
    updating_ = false;
    if (frame_requested_) {
        host_.request_frame();
    }
    if (closed) {
        closing_ = false;
        host_.closed();
    }
    return damage_;
}

// Notes that something has to be done for a node, and tells the ones around it
// where to look. Everything above a node with the second flag has it too.
void Tree::mark(Node &node, std::uint32_t self, std::uint32_t above) {
    node.flags_ |= self;
    content_known_ = content_known_ && above != flag::inside;
    for (Node *parent = node.parent_; parent != nullptr && !parent->has(above);
         parent = parent->parent_) {
        parent->flags_ |= above;
    }
}

// Whether two texts are the same but for what a click does. If a function of a config
// returns a list with handlers, they are new ones each time.
static bool looks_same(const Value &one, const Value &other) noexcept {
    return !one.parts().empty() && one.text() == other.text() &&
           std::ranges::equal(one.parts(), other.parts(), [](StyledPart a, const StyledPart &b) {
               a.on_click = b.on_click;
               return a == b;
           });
}

// Before is what the property was until now.
void Tree::invalidate(Node &node, Prop prop, const Value &before) {
    switch (info(prop).effect) {
    case Effect::none:
        return;
    case Effect::input:
        if (prop == Prop::focusable && focused() == &node && !node.get(prop).boolean()) {
            drop_focus();
        }
        tooltip_stale_ |=
            prop == Prop::tooltip || prop == Prop::tooltip_side || prop == Prop::tooltip_distance;
        hover_stale_ = true;
        request_frame();
        return;
    case Effect::paint:
        if (prop == Prop::opacity) {
            damage_everything(node);
        } else {
            damage(node);
        }
        if (node.has(flag::placed) && prop == Prop::shadow) {
            add_damage(
                intersection(with_shadows(node.box_, before.shadows(), scale_), clip_around(node)));
        } else if (prop == Prop::focus_width) {
            damage_ring(node, before.number(), node.get(Prop::focus_offset).number());
        } else if (prop == Prop::focus_offset) {
            damage_ring(node, ring_width(node), before.number());
        } else if (prop == Prop::overflow) {
            // Also what is outside, and was visible until now.
            for (const NodePtr &child : node.children_) {
                add_damage(intersection(extent(*child), clip_around(node)));
            }
            // Lists inside make the rows that can be seen now.
            mark(node, flag::moved, flag::moved_inside);
        }
        if (prop == Prop::placeholder || prop == Prop::password_character) {
            node.part<EditPart>().stale = true;
        }
        break;
    case Effect::color:
        damage_color(node);
        break;
    case Effect::place:
        mark(node, flag::moved, flag::moved_inside);
        break;
    case Effect::text:
        if (prop == Prop::text) {
            // Another part may be under the pointer now.
            hover_stale_ |= !before.parts().empty() || !node.get(prop).parts().empty();
            if (looks_same(before, node.get(prop))) {
                request_frame();
                return;
            }
        }
        if (inherited(prop)) {
            const auto again = [this](const auto &self, Node &element) -> void {
                mark(element, flag::text, flag::inside);
                for (const NodePtr &child : element.children_) {
                    self(self, *child);
                }
            };
            again(again, node);
        } else {
            mark(node, prop == Prop::wrap ? flag::text | flag::style : flag::text, flag::inside);
        }
        break;
    case Effect::layout:
        if (prop == Prop::visible) {
            if (node.get(prop).boolean()) {
                node.flags_ &= ~flag::hiding;
                std::erase(leaving_, &node);
                node.set_state(State::leave, false);
                autofocus_ = true;
            } else if (node.has(flag::placed) && start_leave(node)) {
                node.flags_ |= flag::hiding;
                end_input(node);
                break;
            } else {
                hide_now(node);
            }
        }
        if ((prop == Prop::visible || prop == Prop::position) && node.parent_ != nullptr) {
            mark(*node.parent_, flag::children, flag::inside);
        }
        if (is_scroller(node.type_)) {
            mark(node, flag::moved, flag::moved_inside);
        }
        if (prop == Prop::align) {
            for (const NodePtr &child : node.children_) {
                mark(*child, flag::style, flag::inside);
            }
        }
        if (prop == Prop::name || prop == Prop::source) {
            // The old one stays until the new one has loaded.
            node.part<PicturePart>().asked = false;
        }
        // Its own content or border may change without its box changing.
        if (node.children_.empty() || prop == Prop::border_width) {
            damage(node);
        }
        mark(node, flag::style, flag::inside);
        break;
    }
    request_frame();
}

// Takes a node that is no longer visible out of the layout and off the screen.
void Tree::hide_now(Node &node) {
    damage_everything(node);
    node.flags_ &= ~flag::hiding;
    std::erase(leaving_, &node);
    stop_animations(node, true);
    node.set_state(State::leave, false);
    end_input(node);
    end_scrolling(node);
    forget_layout(node);
    if (node.parent_ != nullptr) {
        mark(*node.parent_, flag::children, flag::inside);
    }
}

// Frees what is only needed on screen.
void Tree::forget_layout(Node &node) noexcept {
    for (const NodePtr &child : node.children_) {
        forget_layout(*child);
    }
    if (node.type_ == Type::list) {
        // The rows can be made again.
        auto &list = node.part<ListPart>();
        list.rows.clear();
        node.children_.clear();
    } else if (node.type_ == Type::entry) {
        auto &edit = node.part<EditPart>();
        edit.layout.reset();
        edit.stale = true;
    } else if (node.type_ == Type::icon || node.type_ == Type::image) {
        node.part<PicturePart>() = {};
        node.flags_ &= ~flag::failed; // it may work the next time
    } else if (node.type_ == Type::shader) {
        node.part<ShaderPart>() = {};
    } else if (node.type_ == Type::box || node.type_ == Type::text || node.type_ == Type::button) {
        node.part_.reset();
    }
    node.leave_layout();
    node.flags_ &= ~(flag::placed | flag::entered | flag::stacked | flag::moved_inside);
    node.flags_ |= flag::to_sync;
}

void Tree::destroy(Node &node) {
    if (node.gone()) {
        return;
    }
    if (shown_ && node.has(flag::placed) && start_leave(node)) {
        end_input(node);
        context_.free_slot(node.slot_);
        node.slot_ = 0;
        node.flags_ |= flag::leaving;
        node.flags_ &= ~flag::hiding;
        return;
    }
    damage_everything(node);
    node.parent_->erase(node);
}

// The node is about to be destroyed.
void Tree::forget(Node &node) noexcept {
    if (node.has(flag::animated)) {
        std::erase_if(animations_,
                      [&](const Animation &animation) { return animation.node == &node; });
    }
    // Its fading may have been cut short, because something around it was hidden.
    std::erase(leaving_, &node);
    if (node.has(flag::special)) {
        std::erase(special_, &node);
    }
    hover_stale_ = true;
    // Handles to it become invalid by themselves, but the pointer is still over
    // whatever is around it.
    for (const Node *up = context_.find(hovered_); up != nullptr; up = up->parent_) {
        if (up == &node) {
            hovered_ = node.parent_ != nullptr ? node.parent_->handle() : Handle{};
            break;
        }
    }
}

// --- Damage ---

void Tree::add_damage(const paint::Area &area) noexcept {
    pending_.add(intersection(area, {0, 0, width_, height_}));
}

paint::Area Tree::clip_around(const Node &node) const noexcept {
    paint::Area clip{0, 0, width_, height_};
    for (const Node *parent = node.parent_; parent != nullptr; parent = parent->parent_) {
        if (is_scroller(parent->type_) ||
            parent->get(Prop::overflow).choice<Overflow>() == Overflow::hidden) {
            clip = intersection(clip, parent->box_);
        }
    }
    return clip;
}

void Tree::damage_ring(const Node &node, float width, float offset) {
    if (width > 0 && node.has(flag::placed)) {
        const int more = std::max(to_pixel(ring_reach(width, offset)), 0);
        const paint::Area &box = node.box_;
        add_damage(
            intersection({box.x - more, box.y - more, box.width + 2 * more, box.height + 2 * more},
                         clip_around(node)));
    }
}

// The box together with its shadow, its ring and the letters that stick out.
paint::Area Tree::drawn_area(const Node &node) const noexcept {
    const paint::Area &box = node.box_;
    paint::Area area = box;
    if (uses_text(node) && node.part_ != nullptr) {
        paint::Area ink = node.part<TextPart>().ink;
        ink.x += box.x;
        ink.y += box.y;
        area = bounds(area, ink);
    }
    if (const float width = ring_width(node); width > 0) {
        const int more =
            std::max(to_pixel(ring_reach(width, node.get(Prop::focus_offset).number())), 0);
        area =
            bounds(area, {box.x - more, box.y - more, box.width + 2 * more, box.height + 2 * more});
    }
    return bounds(area, with_shadows(box, node.get(Prop::shadow).shadows(), scale_));
}

paint::Edges Tree::shadow_reach() const noexcept {
    // Large enough that a shadow which is smaller than the box stays inside.
    constexpr int side = 1 << 16;
    const auto area = with_shadows({0, 0, side, side}, root_->target(Prop::shadow).shadows(), 1);
    return {static_cast<float>(-area.y), static_cast<float>(area.x + area.width - side),
            static_cast<float>(area.y + area.height - side), static_cast<float>(-area.x)};
}

// The node and everything inside it.
paint::Area Tree::extent(const Node &node) const noexcept {
    if (!node.has(flag::placed)) {
        return {};
    }
    paint::Area area = drawn_area(node);
    if (is_scroller(node.type_) ||
        node.get(Prop::overflow).choice<Overflow>() == Overflow::hidden) {
        return area;
    }
    for (const NodePtr &child : node.children_) {
        area = bounds(area, extent(*child));
    }
    return area;
}

void Tree::damage(const Node &node) {
    if (node.has(flag::placed)) {
        add_damage(intersection(drawn_area(node), clip_around(node)));
    }
}

void Tree::damage_everything(const Node &node) {
    if (node.has(flag::placed)) {
        add_damage(intersection(extent(node), clip_around(node)));
    }
}

// Whatever is drawn in the color of the text.
void Tree::damage_color(const Node &node) {
    if (!holds_children(node.type_) || node.type_ == Type::button || node.get(Prop::border_width)) {
        damage(node);
    }
    for (const NodePtr &child : node.children_) {
        if (child->given(Prop::color, child->states_ | 1U << running) == nullptr) {
            damage_color(*child);
        }
    }
}

void Tree::use_autofocus() {
    if (!autofocus_) {
        return;
    }
    autofocus_ = false;
    if (focused() != nullptr) {
        return;
    }
    const auto search = [](const auto &self, Node &node) -> Node * {
        if (!node.has(flag::placed) || node.gone() || node.has(flag::hiding)) {
            return nullptr;
        }
        if (node.get(Prop::autofocus).boolean() && node.enabled()) {
            return &node;
        }
        for (const NodePtr &child : node.children_) {
            if (Node *found = self(self, *child)) {
                return found;
            }
        }
        return nullptr;
    };
    if (Node *node = search(search, *root_)) {
        const Handle handle = node->handle();
        set_focus(node, true);
        if ((node = context_.find(handle)) != nullptr) {
            node->scroll_into_view();
        }
    }
}

} // namespace minnow::ui
