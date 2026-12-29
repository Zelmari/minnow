#include "ui/parts.hpp"
#include "ui/tree.hpp"

#include <algorithm>
#include <cmath>
#include <utility>
#include <vector>

namespace minnow::ui {
namespace {

using namespace std::chrono_literals;

// A finger that rested for longer than this starts to be measured again.
constexpr float longest_gap = 0.2F;
// How often handlers may move the focus before it stays where it is. This keeps
// handlers that give it to each other from running forever.
constexpr int most_focus_moves = 8;

Clock::duration seconds(const Value &value) {
    return std::chrono::duration_cast<Clock::duration>(
        std::chrono::duration<float>(value.number()));
}

bool has_tooltip(const Node &node) noexcept {
    const Value &tooltip = node.get(Prop::tooltip);
    return tooltip.kind() == Value::Kind::callback || !tooltip.text().empty();
}

float distance(paint::Point a, paint::Point b) noexcept {
    return std::hypot(a.x - b.x, a.y - b.y);
}

// Whether a point is inside of a box with round corners. Real pixels.
bool inside(const paint::Area &box, const paint::Corners &corners, float x, float y) noexcept {
    const float left = x - static_cast<float>(box.x);
    const float top = y - static_cast<float>(box.y);
    const float right = static_cast<float>(box.width) - left;
    const float bottom = static_cast<float>(box.height) - top;
    if (left < 0 || top < 0 || right <= 0 || bottom <= 0) {
        return false;
    }
    const auto cut = [](float radius, float a, float b) {
        return a < radius && b < radius && std::hypot(radius - a, radius - b) > radius;
    };
    return !cut(corners.top_left, left, top) && !cut(corners.top_right, right, top) &&
           !cut(corners.bottom_right, right, bottom) && !cut(corners.bottom_left, left, bottom);
}

// Whether a click on this part does the same as one on the part that was pressed. The
// text can change in between, and then another link must not open by accident.
bool same_target(const Value &text, int part, const Value &before, int pressed) noexcept {
    const StyledPart &now = text.parts()[static_cast<std::size_t>(part)];
    const StyledPart &then = before.parts()[static_cast<std::size_t>(pressed)];
    // Pieces with styles of their own can belong to the same link or handler.
    if (now.on_click == then.on_click) {
        return now.on_click != 0 || now.link == then.link;
    }
    // A function that returns the text makes new handlers each time. Others can have the
    // same letters, so only the place tells which one it is.
    const auto letters = [](const Value &value, const StyledPart &piece) {
        return value.text().substr(piece.begin, piece.end - piece.begin);
    };
    return part == pressed && now.on_click != 0 && then.on_click != 0 && now.link == then.link &&
           letters(text, now) == letters(before, then);
}

bool is_control(Type type) noexcept {
    return type == Type::button || type == Type::slider || type == Type::switch_ ||
           type == Type::entry;
}

// Whether a key types something, or could have. Keysyms above 0xff00 are keys
// such as Escape, apart from the numbers of the keypad.
bool types_text(const KeyInput &input) noexcept {
    const auto key = static_cast<std::uint32_t>(input.key);
    const bool letter =
        key != 0 && (key < 0xfe00 || key > 0xffff || (key >= 0xffaa && key <= 0xffbd));
    const bool shortcut = input.modifiers.control || input.modifiers.alt || input.modifiers.super;
    const bool text = !input.text.empty() &&
                      static_cast<unsigned char>(input.text.front()) >= 0x20 &&
                      input.text.front() != 0x7f;
    return !shortcut && (letter || text);
}

} // namespace

// --- Finding elements ---

// Positions count from the root, so they stay right when the room around it
// changes. Boxes count from the edge of the window.
paint::Point Tree::to_pixels(paint::Point position) const noexcept {
    return {position.x * scale_ + placed_around_.left, position.y * scale_ + placed_around_.top};
}

Node *Tree::hit(paint::Point position) const noexcept {
    if (!shown_ || closing_ || !std::isfinite(position.x) || !std::isfinite(position.y)) {
        return nullptr;
    }
    const auto [x, y] = to_pixels(position);
    const auto search = [&](const auto &self, Node &node) -> Node * {
        if (!node.has(flag::placed) || node.has(flag::leaving | flag::hiding)) {
            return nullptr;
        }
        const bool within = inside(node.box_, corners(node), x, y);
        if (!within && (is_scroller(node.type_) ||
                        node.get(Prop::overflow).choice<Overflow>() == Overflow::hidden)) {
            return nullptr;
        }
        for (std::size_t i = node.children_.size(); i-- != 0;) {
            if (Node *found = self(self, *node.children_[i])) {
                return found;
            }
        }
        // Something that can be seen also hides what is behind it.
        const paint::Fill fill = node.get(Prop::background).fill();
        return within && (node.has(flag::interactive) || fill.kind != paint::Fill::Kind::none)
                   ? &node
                   : nullptr;
    };
    return search(search, *root_);
}

// The number of the part of a text that is under the pointer, or -1. While the text
// waits for its new layout, the one on screen has other parts.
int Tree::part_under_pointer(Node *node) {
    if (node == nullptr || !pointer_inside_ || !uses_text(*node) || !node->has(flag::placed) ||
        node->has(flag::text) || node->get(Prop::text).parts().empty()) {
        return -1;
    }
    const auto [layout, place] = place_text(*node);
    const auto [x, y] = to_pixels(pointer_);
    const int part = layout->span_at({x - place.x, y - place.y});
    node->part<TextPart>().drop_layout(node->text());
    return part;
}

std::optional<paint::Point> Tree::find_part(Node &node, std::size_t part) {
    const auto &text = node.get(Prop::text);
    if (!uses_text(node) || !node.has(flag::placed) || node.has(flag::text) ||
        part >= text.parts().size()) {
        return std::nullopt;
    }
    const auto [layout, place] = place_text(node);
    std::optional<paint::Point> found;
    for (const auto &rect : layout->selection(text.parts()[part].begin, text.parts()[part].end)) {
        const paint::Point middle{rect.x + rect.width / 2, rect.y + rect.height / 2};
        if (!found && layout->span_at(middle) == static_cast<int>(part)) {
            found = {(place.x + middle.x) / scale_, (place.y + middle.y) / scale_};
        }
    }
    node.part<TextPart>().drop_layout(node.text());
    return found;
}

bool Tree::can_click(const Node &node, const StyledPart &part) noexcept {
    return part.on_click != 0 || (!part.link.empty() && node.target(Prop::on_link));
}

// text: a copy, because the handler may change that of the node.
void Tree::click_part(Node &node, const Value &text, int part, Modifiers modifiers) {
    const StyledPart &clicked = text.parts()[static_cast<std::size_t>(part)];
    Event event{.handler = clicked.on_click != 0 ? Prop::on_click : Prop::on_link,
                .modifiers = modifiers,
                .clicks = std::max(clicks_, 1),
                .text = clicked.link};
    emit(node, event,
         clicked.on_click != 0 ? Value::callback(clicked.on_click) : node.target(Prop::on_link));
}

// --- Telling the host ---

// Runs the handler of a node, if it has one. The node may be gone afterwards.
bool Tree::emit(Node &node, Event &event) {
    return emit(node, event, node.target(event.handler));
}

bool Tree::emit(Node &node, Event &event, const Value &callback) {
    if (!callback || !node.enabled()) {
        return false;
    }
    const paint::Rect box = node.box();
    const auto [x, y] = to_pixels(pointer_);
    event.position = {x / scale_ - box.x, y / scale_ - box.y};
    return host_.handle(node, callback.index(), event);
}

bool Tree::emit(Handle handle, Event event) {
    Node *node = context_.find(handle);
    return node != nullptr && emit(*node, event);
}

// --- Hovering ---

void Tree::refresh_hover() {
    hover_stale_ = false;
    Node *next = pointer_inside_ ? hit(pointer_) : nullptr;
    const Press &press = presses_[static_cast<std::size_t>(Button::left)];
    if (press.active) {
        // While a button is held, everything else stays quiet.
        const Node *held = context_.find(press.node);
        if (held != nullptr && !is_part_of(next, *held)) {
            next = nullptr;
        }
    }
    set_hover(next);
    refresh_tooltip();
    refresh_cursor();
}

// Elements can also move under a pointer that rests. If hovering moves an
// element away from the pointer, that would go back and forth forever, so it
// stops after a while and waits for the user.
void Tree::follow_hover() {
    constexpr int most_changes = 50;
    if (!hover_stale_) {
        return;
    }
    if (hover_changes_ >= most_changes) {
        hover_stale_ = false;
        return;
    }
    const Handle before = hovered_;
    refresh_hover();
    hover_changes_ += hovered_ == before ? 0 : 1;
}

void Tree::set_hover(Node *next) {
    Node *old = context_.find(hovered_);
    if (old == next) {
        return;
    }
    std::vector<Handle> left;
    std::vector<Handle> entered;
    for (Node *node = old; node != nullptr && (next == nullptr || !is_part_of(next, *node));
         node = node->parent_) {
        left.push_back(node->handle());
    }
    for (Node *node = next; node != nullptr && (old == nullptr || !is_part_of(old, *node));
         node = node->parent_) {
        entered.push_back(node->handle());
    }
    hovered_ = next != nullptr ? next->handle() : Handle{};
    // First every state, then the handlers, because those can change anything.
    for (const Handle handle : left) {
        if (Node *node = context_.find(handle)) {
            node->set_state(State::hover, false);
        }
    }
    for (const Handle handle : entered) {
        if (Node *node = context_.find(handle); node != nullptr && node->enabled()) {
            node->set_state(State::hover, true);
        }
    }
    for (const Handle handle : left) {
        emit(handle, {.handler = Prop::on_leave});
    }
    for (std::size_t i = entered.size(); i-- != 0;) {
        emit(entered[i], {.handler = Prop::on_enter});
    }
}

void Tree::refresh_cursor() {
    // Without one for all elements, some have a cursor of their own.
    const Value *all =
        defaults_ ? defaults_->find(Defaults::Group::all(), Prop::cursor, 1) : nullptr;
    Cursor cursor = all != nullptr ? all->choice<Cursor>() : Cursor::default_;
    Node *const under = context_.find(hovered_);
    const int part = part_under_pointer(under);
    for (const Node *node = under; node != nullptr; node = node->parent_) {
        if (node == under && part >= 0 && node->enabled()) {
            const StyledPart &styled =
                node->get(Prop::text).parts()[static_cast<std::size_t>(part)];
            const auto links = node->get(Prop::link_style).parts();
            const auto own = styled.cursor || styled.link.empty() || links.empty()
                                 ? styled.cursor
                                 : links.front().cursor;
            if (own) {
                cursor = static_cast<Cursor>(*own);
                break;
            }
            if (all == nullptr && can_click(*node, styled)) {
                cursor = Cursor::pointer;
                break;
            }
        }
        if (const Value *own = node->special(Prop::cursor, node->states_)) {
            cursor = own->choice<Cursor>();
            break;
        }
        if (all != nullptr || !node->enabled()) {
            continue;
        }
        if (node->type_ == Type::entry) {
            cursor = Cursor::text;
            break;
        }
        if (node->target(Prop::on_click) || node->type_ == Type::switch_) {
            cursor = Cursor::pointer;
            break;
        }
    }
    if (cursor != cursor_) {
        cursor_ = cursor;
        host_.cursor_changed(cursor);
    }
}

// --- Timers ---

// Asks for the earliest of the things that wait: a long press or a tooltip.
void Tree::refresh_timer() {
    std::optional<Time> next;
    const Press &press = presses_[static_cast<std::size_t>(Button::left)];
    if (press.active && press.long_press != Time()) {
        next = press.long_press;
    }
    if (tooltip_ && tooltip_state_ == Tooltip::waiting && (!next || tooltip_time_ < *next)) {
        next = tooltip_time_;
    }
    if (move_time_ && (!next || *move_time_ < *next)) {
        next = move_time_;
    }
    if (next != timer_) {
        timer_ = next;
        host_.wake_at(next);
    }
}

void Tree::wake(Time now) {
    now_ = now;
    timer_.reset();
    if (move_time_ && now >= *move_time_) {
        move_time_.reset();
        request_frame();
    }
    Press &press = presses_[static_cast<std::size_t>(Button::left)];
    if (press.active && press.long_press != Time() && now >= press.long_press) {
        press.long_press = {};
        press.used = true;
        emit(press.node, {.handler = Prop::on_long_press});
    }
    if (hover_stale_) {
        refresh_hover();
    }
    if (tooltip_ && tooltip_state_ == Tooltip::waiting && now >= tooltip_time_) {
        if (Node *node = context_.find(tooltip_)) {
            tooltip_state_ = Tooltip::shown;
            host_.tooltip_changed(node);
        } else {
            tooltip_ = {};
        }
    }
    refresh_timer();
}

// Shows the tooltip of what is under the pointer, after a moment.
void Tree::refresh_tooltip() {
    Node *node = context_.find(hovered_);
    while (node != nullptr && !has_tooltip(*node)) {
        node = node->parent_;
    }
    const Handle next = node != nullptr && pointer_inside_ ? node->handle() : Handle{};
    const bool stale = std::exchange(tooltip_stale_, false);
    const bool shown = tooltip_state_ == Tooltip::shown;
    if (next == tooltip_) {
        if (next && shown && stale) {
            host_.tooltip_changed(node);
        }
        return;
    }
    tooltip_state_ = Tooltip::waiting;
    tooltip_ = next;
    tooltip_time_ = next ? now_ + seconds(node->get(Prop::tooltip_delay)) : now_;
    refresh_timer();
    if (shown) {
        host_.tooltip_changed(nullptr);
    }
}

// --- Pointer ---

void Tree::pointer_move(paint::Point position, Time now) {
    if (!shown_ || !std::isfinite(position.x) || !std::isfinite(position.y)) {
        return;
    }
    now_ = now;
    pointer_ = position;
    pointer_inside_ = true;
    hover_changes_ = 0;
    refresh_hover();
    drag(now);
}

void Tree::pointer_leave() {
    if (!pointer_inside_) {
        return;
    }
    pointer_inside_ = false;
    refresh_hover();
}

void Tree::pointer_button(Button button, bool pressed, Modifiers modifiers, Time now) {
    if (!shown_ || button > Button::other) {
        return;
    }
    now_ = now;
    if (tooltip_) {
        // Clicking means that the user knows what it does.
        const Tooltip before = std::exchange(tooltip_state_, Tooltip::dismissed);
        refresh_timer();
        if (before == Tooltip::shown) {
            host_.tooltip_changed(nullptr);
        }
    }
    if (pressed) {
        press(button, modifiers, now);
    } else {
        release(button, modifiers, now);
    }
}

void Tree::press(Button button, Modifiers modifiers, Time now) {
    uses_pointer_ = true;
    hover_changes_ = 0;
    if (hover_stale_) {
        refresh_hover();
    }
    Press &press = presses_[static_cast<std::size_t>(button)];
    press = {};
    const bool left = button == Button::left;
    const Prop click = button == Button::right    ? Prop::on_right_click
                       : button == Button::middle ? Prop::on_middle_click
                                                  : Prop::on_click;
    const auto wants = [&](const Node &node) {
        if (node.target(Prop::on_press) || node.target(Prop::on_release) ||
            (button <= Button::middle && node.target(click))) {
            return true;
        }
        if (button == Button::middle) {
            return node.type_ == Type::entry;
        }
        return left && (is_control(node.type_) || node.target(Prop::on_double_click) ||
                        node.target(Prop::on_long_press) || node.target(Prop::on_drag));
    };
    Node *node = context_.find(hovered_);
    int part = left ? part_under_pointer(node) : -1;
    if (part >= 0 &&
        !can_click(*node, node->get(Prop::text).parts()[static_cast<std::size_t>(part)])) {
        part = -1;
    }
    while (node != nullptr && part < 0 && !wants(*node)) {
        node = node->parent_;
    }
    if (left) {
        // Scrollbars are on top of what is inside.
        for (Node *area = context_.find(hovered_); area != nullptr; area = area->parent_) {
            if (!is_scroller(area->type_)) {
                continue;
            }
            const paint::Rect thumb = scroll_thumb(*area);
            // A little larger than it looks.
            const auto [x, y] = to_pixels(pointer_);
            const float more = area->get(Prop::scrollbar_grab).number() * scale_;
            if (thumb.width > 0 && x >= thumb.x - more && y >= thumb.y - more &&
                x < thumb.x + thumb.width + more && y < thumb.y + thumb.height + more) {
                press.node = area->handle();
                press.start = pointer_;
                press.active = press.scrolling = press.used = true;
                auto &scroll = area->part<ScrollPart>();
                scroll.gliding = false;
                scroll.from = scroll.position;
                return;
            }
        }
    }
    if (node == nullptr || !node->enabled()) {
        return;
    }
    const Handle handle = node->handle();
    press.node = handle;
    press.start = pointer_;
    press.active = true;
    if (part >= 0) {
        press.part = part;
        press.text = node->get(Prop::text);
    }
    if (left) {
        const bool again =
            last_click_ == handle &&
            now - last_click_time_ < seconds(node->get(Prop::double_click_time)) &&
            distance(last_click_position_, pointer_) <= node->get(Prop::drag_distance).number();
        clicks_ = again ? clicks_ + 1 : 1;
        last_click_ = handle;
        last_click_time_ = now;
        last_click_position_ = pointer_;
        if (node->target(Prop::on_long_press)) {
            press.long_press = now + seconds(node->get(Prop::long_press_time));
            refresh_timer();
        }
        node->set_state(State::pressed, true);
        if (!press.active) {
            return; // it hides when it is pressed
        }
        // Clicking a button leaves the focus where it is, so a search entry
        // keeps the keyboard.
        const Value *focusable = node->configured(Prop::focusable, node->states_);
        if (focusable != nullptr ? focusable->boolean() : node->type_ == Type::entry) {
            set_focus(node, false);
        }
        node = context_.find(handle);
        if (node == nullptr || !press.active) {
            return;
        }
        if (node->type_ == Type::slider) {
            drag(now);
        } else if (node->type_ == Type::entry) {
            edit_press(*node, clicks_, modifiers.shift);
        }
    }
    emit(handle, {.handler = Prop::on_press,
                  .button = button,
                  .modifiers = modifiers,
                  .clicks = left ? clicks_ : 1});
}

// Follows the pointer while the left button is held.
void Tree::drag(Time now) {
    Press &press = presses_[static_cast<std::size_t>(Button::left)];
    Node *node = press.active ? context_.find(press.node) : nullptr;
    if (node == nullptr) {
        return;
    }
    const paint::Point moved{pointer_.x - press.start.x, pointer_.y - press.start.y};
    if (press.scrolling) {
        auto &scroll = node->part<ScrollPart>();
        const bool sideways = node->get(Prop::horizontal).boolean();
        const float by = sideways ? moved.x : moved.y;
        if (finger_) {
            const double before = scroll.position;
            set_scroll(*node, scroll.from - by);
            const float seconds = std::chrono::duration<float>(now - scroll.last_move).count();
            if (seconds > 0) {
                const float speed = static_cast<float>(scroll.position - before) / seconds;
                follow_speed(*node, speed, seconds);
                scroll.last_move = now;
            }
            return;
        }
        const paint::Rect thumb = scroll_thumb(*node);
        const float track = sideways ? static_cast<float>(node->box_.width) - thumb.width
                                     : static_cast<float>(node->box_.height) - thumb.height;
        if (track > 0) {
            set_scroll(*node,
                       scroll.from + static_cast<double>(by * scale_ / track) * scroll.limit());
        }
        return;
    }
    if (node->type_ == Type::slider) {
        const paint::Rect box = content_box(*node);
        const bool vertical = node->get(Prop::vertical).boolean();
        const float length = vertical ? box.height : box.width;
        const float knob = std::fmin(node->get(Prop::knob_size).number() * scale_, length);
        const auto [x, y] = to_pixels(pointer_);
        const float at = vertical ? box.y + box.height - y : x - box.x;
        const float part = length > knob ? (at - knob / 2) / (length - knob) : 0;
        const float low = node->get(Prop::min).number();
        const float high = node->get(Prop::max).number();
        set_slider(*node, low + std::clamp(part, 0.F, 1.F) * (high - low), true);
        return;
    }
    if (node->type_ == Type::entry) {
        if (press.dragging || distance(press.start, pointer_) > 1) {
            press.dragging = true;
            edit_press(*node, clicks_, true);
        }
        return;
    }
    const float needed =
        node->get(finger_ ? Prop::touch_drag_distance : Prop::drag_distance).number();
    if (!press.dragging && distance(press.start, pointer_) <= needed) {
        return;
    }
    const bool first = !press.dragging;
    if (first) {
        // A finger that moves away scrolls, unless the element follows it.
        if (finger_ && !node->target(Prop::on_drag)) {
            for (Node *area = node; area != nullptr; area = area->parent_) {
                if (is_scroller(area->type_) && area->part<ScrollPart>().limit() > 0 &&
                    area->get(Prop::horizontal).boolean() ==
                        (std::abs(moved.x) > std::abs(moved.y))) {
                    node->set_state(State::pressed, false);
                    auto &scroll = area->part<ScrollPart>();
                    scroll.gliding = false;
                    scroll.from = scroll.position;
                    scroll.speed = 0;
                    scroll.last_move = now;
                    press.node = area->handle();
                    press.start = pointer_;
                    press.scrolling = press.used = true;
                    press.long_press = {};
                    refresh_timer();
                    return;
                }
            }
        }
        press.dragging = true;
        press.long_press = {};
        refresh_timer();
        if (!node->target(Prop::on_drag)) {
            return;
        }
        press.used = true;
    }
    const Handle handle = press.node;
    if (first) {
        emit(handle, {.handler = Prop::on_drag, .phase = Event::Phase::start});
        if (!press.active) {
            return;
        }
    }
    emit(handle, {.handler = Prop::on_drag, .delta = moved, .phase = Event::Phase::move});
}

// Whether a finger that lets go now was fast enough to let the area glide on.
bool Tree::flicks(const Node &node, Time now) const noexcept {
    const auto &scroll = node.part<ScrollPart>();
    return now - scroll.last_move < seconds(node.get(Prop::flick_pause)) &&
           std::abs(scroll.speed) > node.get(Prop::flick_min_speed).number();
}

// Fingers tremble, so their speed is a mean of the last moments.
void Tree::follow_speed(Node &node, float speed, float seconds) noexcept {
    auto &scroll = node.part<ScrollPart>();
    const float over = node.get(Prop::flick_smoothing).number();
    scroll.speed += (speed - scroll.speed) * (over > seconds ? seconds / over : 1);
}

void Tree::release(Button button, Modifiers modifiers, Time now) {
    const Press press = std::exchange(presses_[static_cast<std::size_t>(button)], {});
    if (!press.active) {
        return;
    }
    refresh_timer();
    hover_stale_ = true;
    if (Node *node = context_.find(press.node)) {
        if (press.scrolling) {
            if (finger_ && flicks(*node, now)) {
                flick(*node);
            }
            refresh_hover();
            return;
        }
        if (button == Button::left) {
            node->set_state(State::pressed, false);
        }
        const Node *under = pointer_inside_ ? hit(pointer_) : nullptr;
        const bool inside = under != nullptr && is_part_of(under, *node);
        int part = press.part >= 0 ? part_under_pointer(node) : -1;
        if (part >= 0 && !same_target(node->get(Prop::text), part, press.text, press.part)) {
            part = -1;
        }
        const Value text = part >= 0 ? node->get(Prop::text) : Value();
        emit(press.node, {.handler = Prop::on_release,
                          .button = button,
                          .modifiers = modifiers,
                          .delta = {pointer_.x - press.start.x, pointer_.y - press.start.y}});
        if (press.dragging) {
            emit(press.node, {.handler = Prop::on_drag,
                              .delta = {pointer_.x - press.start.x, pointer_.y - press.start.y},
                              .phase = Event::Phase::end});
        }
        node = context_.find(press.node);
        if (node != nullptr && node->type_ == Type::entry && button == Button::left) {
            if (const auto text = node->part<EditPart>().buffer.selection(); !text.empty()) {
                host_.copy(text, true);
            }
            node = context_.find(press.node);
        }
        if (node != nullptr && node->type_ == Type::slider && button == Button::left) {
            Event event{.handler = Prop::on_change, .value = node->target(Prop::value).number()};
            emit(*node, event);
        } else if (node != nullptr && node->has(flag::placed) && !node->has(flag::hiding) &&
                   inside && !press.used && node->enabled()) {
            if (press.part >= 0) {
                if (part >= 0) {
                    click_part(*node, text, part, modifiers);
                }
            } else if (button == Button::left) {
                click(*node, modifiers);
            } else if (button == Button::right || button == Button::middle) {
                if (button == Button::middle && node->type_ == Type::entry) {
                    edit_press(*node, 1, false);
                    set_focus(node, false);
                    host_.request_paste(true);
                }
                emit(press.node, {.handler = button == Button::right ? Prop::on_right_click
                                                                     : Prop::on_middle_click,
                                  .button = button,
                                  .modifiers = modifiers});
            }
        }
    }
    refresh_hover();
}

void Tree::click(Node &node, Modifiers modifiers) {
    const Handle handle = node.handle();
    const int clicks = std::max(clicks_, 1);
    activate(node, modifiers);
    if (clicks == 2) {
        emit(handle, {.handler = Prop::on_double_click, .modifiers = modifiers, .clicks = 2});
    }
}

// What a click, Enter and Space have in common.
void Tree::activate(Node &node, Modifiers modifiers) {
    const Handle handle = node.handle();
    if (node.type_ == Type::switch_) {
        const bool on = !node.target(Prop::checked).boolean();
        node.set(Prop::checked, Value::boolean(on));
        emit(handle, {.handler = Prop::on_change, .checked = on});
    }
    emit(handle,
         {.handler = Prop::on_click, .modifiers = modifiers, .clicks = std::max(clicks_, 1)});
}

// Ends every press inside of a node that goes away.
void Tree::end_presses(const Node &around) {
    for (Press &press : presses_) {
        Node *node = press.active ? context_.find(press.node) : nullptr;
        if (node == nullptr || !is_part_of(node, around)) {
            continue;
        }
        if (press.dragging) {
            ended_.emplace_back(press.node,
                                Event{.handler = Prop::on_drag, .phase = Event::Phase::end});
        }
        press = {};
        node->set_state(State::pressed, false);
    }
    refresh_timer();
}

// Ends whatever the user is doing with something inside of a node that goes away.
void Tree::end_input(const Node &around) {
    end_presses(around);
    if (is_part_of(focused(), around)) {
        drop_focus();
    }
    hover_stale_ = true;
    request_frame();
}

void Tree::run_ended() {
    for (const auto &[node, event] : std::exchange(ended_, {})) {
        emit(node, event);
    }
}

void Tree::cancel_press() {
    for (Press &press : presses_) {
        const Press old = std::exchange(press, {});
        if (Node *node = old.active ? context_.find(old.node) : nullptr) {
            node->set_state(State::pressed, false);
            if (old.dragging) {
                emit(old.node, {.handler = Prop::on_drag, .phase = Event::Phase::end});
            }
        }
    }
    finger_.reset();
    refresh_timer();
}

void Tree::pointer_scroll(const ScrollInput &input, Modifiers modifiers, Time now) {
    if (!shown_ || !std::isfinite(input.delta.x) || !std::isfinite(input.delta.y) ||
        !std::isfinite(input.notches.x) || !std::isfinite(input.notches.y)) {
        return;
    }
    hover_changes_ = 0;
    if (hover_stale_) {
        refresh_hover();
    }
    std::vector<Handle> around;
    for (Node *node = context_.find(hovered_); node != nullptr; node = node->parent_) {
        around.push_back(node->handle());
    }
    const bool wheel = input.notches.x != 0 || input.notches.y != 0;
    for (const Handle handle : around) {
        Node *node = context_.find(handle);
        if (node == nullptr) {
            continue;
        }
        if (is_scroller(node->type_)) {
            auto &scroll = node->part<ScrollPart>();
            if (input.finished) {
                if (!wheel && flicks(*node, now)) {
                    flick(*node);
                }
                scroll.speed = 0;
                return;
            }
            const double before = scroll.position;
            if (scroll_by(*node, input.delta, wheel)) {
                if (!wheel) {
                    const float seconds =
                        std::chrono::duration<float>(now - scroll.last_move).count();
                    if (seconds > longest_gap) {
                        scroll.speed = 0;
                    } else if (seconds > 0) {
                        const float speed = static_cast<float>(scroll.position - before) / seconds;
                        follow_speed(*node, speed, seconds);
                    }
                    scroll.last_move = now;
                }
                return;
            }
        }
        if (!input.finished) {
            Event event{.handler = Prop::on_scroll,
                        .modifiers = modifiers,
                        .delta = input.delta,
                        .notches = input.notches};
            if (emit(*node, event)) {
                return;
            }
        }
    }
}

// --- Touch ---

void Tree::touch_down(int finger, paint::Point position, Time now) {
    if (finger_ || !shown_) {
        return;
    }
    finger_ = finger;
    pointer_move(position, now);
    press(Button::left, {}, now);
    Press &press = presses_[static_cast<std::size_t>(Button::left)];
    if (!press.active) {
        // Nothing to press here, but there may be something to scroll.
        for (Node *node = context_.find(hovered_); node != nullptr; node = node->parent_) {
            if (is_scroller(node->type_)) {
                press.node = node->handle();
                press.start = pointer_;
                press.active = press.used = true;
                break;
            }
        }
    }
}

void Tree::touch_move(int finger, paint::Point position, Time now) {
    if (finger_ == finger) {
        pointer_move(position, now);
    }
}

void Tree::touch_up(int finger, Time now) {
    if (finger_ != finger) {
        return;
    }
    release(Button::left, {}, now);
    finger_.reset();
    // A finger that is gone hovers over nothing.
    pointer_leave();
}

void Tree::touch_cancel() {
    if (finger_) {
        cancel_press();
        pointer_leave();
    }
}

// --- Sliders ---

void Tree::set_slider(Node &node, float value, bool dragging) {
    const float low = node.get(Prop::min).number();
    const float high = std::fmax(node.get(Prop::max).number(), low);
    const float step = node.get(Prop::step).number();
    if (step > 0) {
        value = low + std::round((value - low) / step) * step;
    }
    value = std::clamp(value, low, high);
    if (!std::isfinite(value) || value == node.target(Prop::value).number()) {
        return;
    }
    node.set(Prop::value, Value::number(value));
    // While it is dragged, the knob stays under the pointer.
    if (dragging) {
        stop_animations(node, false);
        damage(node);
    }
    Event event{.handler = Prop::on_change, .value = value, .dragging = dragging};
    emit(node, event);
}

bool Tree::slider_key(Node &node, Key key) {
    const float low = node.get(Prop::min).number();
    const float high = node.get(Prop::max).number();
    const float now = node.target(Prop::value).number();
    const auto length = [&](Prop prop) {
        const Value &value = node.get(prop);
        return value.kind() == Value::Kind::percent ? value.number() * (high - low) / 100
                                                    : value.number();
    };
    float step = node.get(Prop::step).number();
    if (!(step > 0)) {
        step = length(Prop::key_step);
    }
    const float large = std::fmax(length(Prop::page_step), step);
    switch (key) {
    case Key::left:
    case Key::down:
        set_slider(node, now - step, false);
        return true;
    case Key::right:
    case Key::up:
        set_slider(node, now + step, false);
        return true;
    case Key::page_down:
        set_slider(node, now - large, false);
        return true;
    case Key::page_up:
        set_slider(node, now + large, false);
        return true;
    case Key::home:
        set_slider(node, low, false);
        return true;
    case Key::end:
        set_slider(node, high, false);
        return true;
    default:
        return false;
    }
}

// --- Keyboard ---

bool Tree::set_focus(Node *node, bool visible) {
    if (node != nullptr && (!node->enabled() || node->tree_ != this || node->gone())) {
        return true;
    }
    Node *old = focused();
    if (node == old) {
        if (node != nullptr && visible && !focus_visible_) {
            focus_visible_ = true;
            node->set_state(State::focused, true);
        }
        return true;
    }
    if (node != nullptr && focus_moves_ >= most_focus_moves) {
        return false;
    }
    const bool first = focus_moves_ == 0;
    ++focus_moves_;
    const Handle before = move_focus(node, visible);
    const Handle after = focus_;
    run_ended();
    emit(before, {.handler = Prop::on_blur});
    if (focus_ == after) {
        emit(after, {.handler = Prop::on_focus});
    }
    if (first) {
        focus_moves_ = 0;
    }
    return true;
}

// Runs no handlers. Returns what had the focus before.
Handle Tree::move_focus(Node *node, bool visible) {
    Node *old = focused();
    const Handle before = std::exchange(focus_, node != nullptr ? node->handle() : Handle{});
    focus_visible_ = visible;
    if (old != nullptr) {
        if (old->type_ == Type::entry) {
            auto &edit = old->part<EditPart>();
            if (!edit.composition.empty()) {
                edit.composition.clear();
                edit.stale = true;
            }
            damage(*old);
        }
        old->set_state(State::focused, false);
    }
    if (node != nullptr) {
        // Text entries always show it, others only to those who use the keyboard.
        node->set_state(State::focused, visible || node->type_ == Type::entry);
        if (node->type_ == Type::entry) {
            damage(*node);
        }
    }
    request_frame();
    return before;
}

// Takes the focus away in the middle of a change.
void Tree::drop_focus() {
    if (focused() != nullptr) {
        ended_.emplace_back(move_focus(nullptr, false), Event{.handler = Prop::on_blur});
    }
}

void Tree::clear_focus() {
    set_focus(nullptr, false);
}

bool Tree::focus_next(bool backwards) {
    std::vector<Node *> stops;
    const auto collect = [&](const auto &self, Node &node) -> void {
        if (!node.has(flag::placed) || node.has(flag::leaving | flag::hiding)) {
            return;
        }
        const Value *own = node.configured(Prop::focusable, node.states_);
        const bool stop = own != nullptr
                              ? own->boolean()
                              : node.get(Prop::focusable).boolean() || node.target(Prop::on_click);
        if (stop && node.enabled()) {
            stops.push_back(&node);
        }
        for (const NodePtr &child : node.children_) {
            self(self, *child);
        }
    };
    collect(collect, *root_);
    if (stops.empty()) {
        return false;
    }
    const auto now = std::ranges::find(stops, focused());
    std::size_t next = backwards ? stops.size() - 1 : 0;
    if (now != stops.end()) {
        const auto index = static_cast<std::size_t>(now - stops.begin());
        next = (index + (backwards ? stops.size() - 1 : 1)) % stops.size();
    }
    Node *node = stops[next];
    const Handle handle = node->handle();
    set_focus(node, true);
    if ((node = context_.find(handle)) != nullptr) {
        if (node->type_ == Type::entry) {
            node->select_all();
        }
        node->scroll_into_view();
    }
    return true;
}

void Tree::keyboard_enter() {
    has_keyboard_ = true;
    if (Node *node = focused()) {
        damage(*node);
        request_frame();
    }
}

void Tree::keyboard_leave() {
    has_keyboard_ = false;
    if (Node *node = focused()) {
        damage(*node);
        request_frame();
    }
}

bool Tree::key_press(const KeyInput &input, Time now) {
    if (!shown_ || closing_) {
        return false;
    }
    now_ = now;
    uses_pointer_ = false;
    hover_changes_ = 0;
    Node *focus = focused();
    // Letters typed into a password entry are nobody else's business.
    const bool secret = focus != nullptr && focus->type_ == Type::entry &&
                        focus->part<EditPart>().buffer.secret() != nullptr && types_text(input);
    if (!secret) {
        std::vector<Handle> around;
        for (Node *node = focus != nullptr ? focus : root_.get(); node != nullptr;
             node = node->parent_) {
            around.push_back(node->handle());
        }
        for (const Handle handle : around) {
            if (emit(handle, {.handler = Prop::on_key,
                              .modifiers = input.modifiers,
                              .key = input.key,
                              .text = input.text,
                              .repeat = input.repeat})) {
                return true;
            }
        }
        focus = focused();
    }
    if (focus != nullptr && focus->type_ == Type::entry && edit_key(*focus, input)) {
        return true;
    }
    if (input.modifiers.control || input.modifiers.alt || input.modifiers.super) {
        return false;
    }
    if (input.key == Key::tab || input.key == Key::left_tab) {
        return focus_next(input.key == Key::left_tab || input.modifiers.shift);
    }
    if (focus == nullptr) {
        return false;
    }
    if (focus->type_ == Type::slider && slider_key(*focus, input.key)) {
        return true;
    }
    const bool enter = input.key == Key::enter || input.key == Key::keypad_enter;
    if ((enter || input.key == Key::space) && focus->type_ != Type::entry && focus->enabled() &&
        (focus->type_ == Type::switch_ || focus->target(Prop::on_click))) {
        if (!input.repeat) {
            clicks_ = 1;
            activate(*focus, input.modifiers);
        }
        return true;
    }
    // Keys that scroll the area around the focus.
    for (Node *node = focus; node != nullptr; node = node->parent_) {
        if (!is_scroller(node->type_)) {
            continue;
        }
        const Value &step = node->get(Prop::page_step);
        const double page =
            step.kind() == Value::Kind::percent
                ? node->part<ScrollPart>().viewport * static_cast<double>(step.number()) / 100
                : static_cast<double>(step.number());
        const double by = input.key == Key::page_down ? page
                          : input.key == Key::page_up ? -page
                                                      : 0;
        if (by != 0 && scroll_far(*node, by, true)) {
            return true;
        }
    }
    return false;
}

bool Tree::key_release(const KeyInput &input, Time /*now*/) {
    if (!shown_ || closing_) {
        return false;
    }
    Node *focus = focused();
    if (focus != nullptr && focus->type_ == Type::entry &&
        focus->part<EditPart>().buffer.secret() != nullptr && types_text(input)) {
        return false;
    }
    std::vector<Handle> around;
    for (Node *node = focus != nullptr ? focus : root_.get(); node != nullptr;
         node = node->parent_) {
        around.push_back(node->handle());
    }
    return std::ranges::any_of(around, [&](Handle handle) {
        return emit(handle, {.handler = Prop::on_key_release,
                             .modifiers = input.modifiers,
                             .key = input.key,
                             .text = input.text});
    });
}

} // namespace minnow::ui
