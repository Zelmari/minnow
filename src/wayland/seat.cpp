#include "wayland/seat.hpp"

#include "wayland/cursor_image.hpp"
#include "wayland/shared_memory.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstring>
#include <sys/mman.h>
#include <sys/stat.h>
#include <tuple>

namespace minnow::wayland {
namespace {

// Room for the rest of the message, which has to stay below 4096 bytes.
constexpr std::size_t surrounding_limit = 4000;
constexpr std::uint32_t keymap_limit = std::uint32_t{4} << 20;

bool continues(char byte) noexcept {
    return (static_cast<unsigned char>(byte) & 0xc0) == 0x80;
}

} // namespace

Excerpt excerpt(const TextField &field) {
    const auto size = static_cast<int>(std::min<std::size_t>(field.text.size(), 1U << 30));
    // Offsets must be in the text and at the start of a character.
    const auto valid = [&](int offset) {
        offset = std::clamp(offset, 0, size);
        while (offset > 0 && offset < size &&
               continues(field.text[static_cast<std::size_t>(offset)])) {
            --offset;
        }
        return offset;
    };
    const int cursor = valid(field.cursor);
    int selection = valid(field.selection);
    constexpr int limit = surrounding_limit;
    if (size <= limit) {
        return {field.text.substr(0, static_cast<std::size_t>(size)), cursor, selection};
    }
    if (std::abs(selection - cursor) > limit) {
        selection = cursor;
    }
    // As much as fits, with the cursor and the selection in the middle.
    const int first = std::min(cursor, selection), last = std::max(cursor, selection);
    int begin = std::clamp(first - (limit - (last - first)) / 2, 0, size - limit);
    while (begin < first && continues(field.text[static_cast<std::size_t>(begin)])) {
        ++begin;
    }
    auto text = cut(std::string_view(field.text).substr(static_cast<std::size_t>(begin)),
                    surrounding_limit);
    return {std::move(text), cursor - begin, selection - begin};
}

struct Seat::Events {
    static void capabilities(Seat &self, std::uint32_t value) { self.capabilities(value); }

    static void pointer_enter(Seat &self, std::uint32_t serial, wl_surface *surface, wl_fixed_t x,
                              wl_fixed_t y) {
        self.pointer_window_ = window_of(surface);
        self.pointer_serial_ = serial;
        self.pointer_at(x, y);
        self.apply_cursor();
        PointerEvent event{.kind = PointerEvent::Kind::enter};
        self.tell_pointer(event);
    }
    static void pointer_leave(Seat &self, std::uint32_t, wl_surface *) { self.pointer_left(); }
    static void pointer_motion(Seat &self, std::uint32_t time, wl_fixed_t x, wl_fixed_t y) {
        self.pointer_at(x, y);
        PointerEvent event{.kind = PointerEvent::Kind::move, .time = time};
        self.tell_pointer(event);
    }
    static void pointer_button(Seat &self, std::uint32_t serial, std::uint32_t time,
                               std::uint32_t button, std::uint32_t state) {
        PointerEvent event{.kind = state == WL_POINTER_BUTTON_STATE_PRESSED
                                       ? PointerEvent::Kind::press
                                       : PointerEvent::Kind::release,
                           .time = time,
                           .button = button,
                           .action = self.action(serial)};
        self.tell_pointer(event);
    }
    static void pointer_axis(Seat &self, std::uint32_t time, std::uint32_t axis, wl_fixed_t value) {
        auto &scroll = self.scroll_;
        scroll.time = time;
        (axis == WL_POINTER_AXIS_VERTICAL_SCROLL ? scroll.scroll_y : scroll.scroll_x) +=
            wl_fixed_to_double(value);
        self.scrolled_ = true;
        if (wl_pointer_get_version(self.pointer_.get()) < WL_POINTER_FRAME_SINCE_VERSION) {
            pointer_frame(self);
        }
    }
    static void pointer_frame(Seat &self) {
        if (std::exchange(self.scrolled_, false)) {
            auto event = std::exchange(self.scroll_, {});
            event.kind = PointerEvent::Kind::scroll;
            self.tell_pointer(event);
        }
    }
    static void pointer_axis_source(Seat &self, std::uint32_t source) {
        if (source <= WL_POINTER_AXIS_SOURCE_WHEEL_TILT) {
            self.scroll_.source = static_cast<PointerEvent::Source>(source);
        }
    }
    static void pointer_axis_stop(Seat &self, std::uint32_t time, std::uint32_t) {
        self.scroll_.time = time;
        self.scroll_.stopped = true;
        self.scrolled_ = true;
    }
    static void pointer_axis_value120(Seat &self, std::uint32_t axis, std::int32_t value) {
        (axis == WL_POINTER_AXIS_VERTICAL_SCROLL ? self.scroll_.wheel_y : self.scroll_.wheel_x) +=
            value;
        self.scrolled_ = true;
    }
    static void pointer_axis_discrete(Seat &self, std::uint32_t axis, std::int32_t steps) {
        pointer_axis_value120(self, axis, std::clamp(steps, -1000, 1000) * 120);
    }

    static void keymap(Seat &self, std::uint32_t format, std::int32_t fd, std::uint32_t size) {
        self.keymap(format, Fd(fd), size);
    }
    static void keyboard_enter(Seat &self, std::uint32_t, wl_surface *surface, wl_array *) {
        self.focus(window_of(surface));
    }
    static void keyboard_leave(Seat &self, std::uint32_t, wl_surface *) { self.keyboard_left(); }
    static void key(Seat &self, std::uint32_t serial, std::uint32_t time, std::uint32_t key,
                    std::uint32_t state) {
        self.key(serial, time, key, state == WL_KEYBOARD_KEY_STATE_PRESSED);
    }
    static void modifiers(Seat &self, std::uint32_t, std::uint32_t held, std::uint32_t latched,
                          std::uint32_t locked, std::uint32_t layout) {
        if (self.keys_ != nullptr) {
            self.keys_->set_modifiers(held, latched, locked, layout);
            self.tell_state();
        }
    }
    static void repeat_info(Seat &self, std::int32_t rate, std::int32_t delay) {
        self.repeat_rate_ = std::clamp(rate, 0, 1000);
        self.repeat_delay_ = std::max(delay, 1);
        if (self.repeat_rate_ == 0) {
            self.repeat_timer_.stop();
        }
    }

    static void touch_down(Seat &self, std::uint32_t serial, std::uint32_t time,
                           wl_surface *surface, std::int32_t id, wl_fixed_t x, wl_fixed_t y) {
        auto *window = window_of(surface);
        if (window == nullptr) {
            return;
        }
        std::erase_if(self.fingers_, [id](const Finger &finger) { return finger.id == id; });
        const auto [left, top] = in_content(*window, x, y);
        const auto &finger = self.fingers_.emplace_back(id, window, left, top);
        window->owner_.touch({.kind = TouchEvent::Kind::down,
                              .id = id,
                              .x = finger.x,
                              .y = finger.y,
                              .time = time,
                              .action = self.action(serial)});
    }
    static void touch_up(Seat &self, std::uint32_t serial, std::uint32_t time, std::int32_t id) {
        const auto found = std::ranges::find(self.fingers_, id, &Finger::id);
        if (found == self.fingers_.end()) {
            return;
        }
        const Finger finger = *found;
        self.fingers_.erase(found);
        finger.window->owner_.touch({.kind = TouchEvent::Kind::up,
                                     .id = id,
                                     .x = finger.x,
                                     .y = finger.y,
                                     .time = time,
                                     .action = self.action(serial)});
    }
    static void touch_motion(Seat &self, std::uint32_t time, std::int32_t id, wl_fixed_t x,
                             wl_fixed_t y) {
        const auto found = std::ranges::find(self.fingers_, id, &Finger::id);
        if (found == self.fingers_.end()) {
            return;
        }
        std::tie(found->x, found->y) = in_content(*found->window, x, y);
        found->window->owner_.touch(
            {.kind = TouchEvent::Kind::move, .id = id, .x = found->x, .y = found->y, .time = time});
    }
    static void touch_cancel(Seat &self) { self.touch_cancelled(); }

    static void text_enter(Seat &self, wl_surface *surface) {
        self.text_surface_ = window_of(surface);
        self.text_window_ =
            self.text_surface_ != nullptr ? &self.text_surface_->key_target() : nullptr;
        self.text_enabled_ = false;
        self.send_text_field();
    }
    static void text_leave(Seat &self, wl_surface *) {
        self.text_surface_ = nullptr;
        auto *window = std::exchange(self.text_window_, nullptr);
        self.text_enabled_ = false;
        self.edit_ = {};
        if (std::exchange(self.preedit_shown_, false) && window != nullptr) {
            window->owner_.edit_text({});
        }
    }
    static void text_preedit(Seat &self, const char *text, std::int32_t begin, std::int32_t end) {
        self.edit_.preedit = text != nullptr ? text : "";
        self.edit_.preedit_begin = begin;
        self.edit_.preedit_end = end;
    }
    static void text_commit(Seat &self, const char *text) {
        self.edit_.insert = text != nullptr ? text : "";
    }
    static void text_delete(Seat &self, std::uint32_t before, std::uint32_t after) {
        self.edit_.delete_before = before;
        self.edit_.delete_after = after;
    }
    static void text_done(Seat &self, std::uint32_t serial) { self.text_done(serial); }

    static constexpr wl_seat_listener seat{
        .capabilities = Callback<capabilities>::call,
        .name = ignore,
    };
    static constexpr wl_pointer_listener pointer{
        .enter = Callback<pointer_enter>::call,
        .leave = Callback<pointer_leave>::call,
        .motion = Callback<pointer_motion>::call,
        .button = Callback<pointer_button>::call,
        .axis = Callback<pointer_axis>::call,
        .frame = Callback<pointer_frame>::call,
        .axis_source = Callback<pointer_axis_source>::call,
        .axis_stop = Callback<pointer_axis_stop>::call,
        .axis_discrete = Callback<pointer_axis_discrete>::call,
        .axis_value120 = Callback<pointer_axis_value120>::call,
        .axis_relative_direction = ignore,
#ifdef WL_POINTER_WARP_SINCE_VERSION
        .warp = ignore, // comes with a newer version than we ask for
#endif
    };
    static constexpr wl_keyboard_listener keyboard{
        .keymap = Callback<keymap>::call,
        .enter = Callback<keyboard_enter>::call,
        .leave = Callback<keyboard_leave>::call,
        .key = Callback<key>::call,
        .modifiers = Callback<modifiers>::call,
        .repeat_info = Callback<repeat_info>::call,
    };
    static constexpr wl_touch_listener touch{
        .down = Callback<touch_down>::call,
        .up = Callback<touch_up>::call,
        .motion = Callback<touch_motion>::call,
        .frame = ignore,
        .cancel = Callback<touch_cancel>::call,
        .shape = ignore,
        .orientation = ignore,
    };
    static constexpr zwp_text_input_v3_listener text_input{
        .enter = Callback<text_enter>::call,
        .leave = Callback<text_leave>::call,
        .preedit_string = Callback<text_preedit>::call,
        .commit_string = Callback<text_commit>::call,
        .delete_surrounding_text = Callback<text_delete>::call,
        .done = Callback<text_done>::call,
        .action = ignore,
        .language = ignore,
        .preedit_hint = ignore,
    };
};

Seat::Seat(Connection::Internal &internal, std::uint32_t name, wl_seat *seat)
    : internal_(internal), name_(name), seat_(seat),
      repeat_timer_(internal.connection.loop(), [this] { repeat(); }) {
    wl_seat_add_listener(seat, &Events::seat, this);
}

void Seat::capabilities(std::uint32_t capabilities) {
    const bool had_keyboard =
        std::exchange(has_keyboard_, (capabilities & WL_SEAT_CAPABILITY_KEYBOARD) != 0);
    if ((capabilities & WL_SEAT_CAPABILITY_POINTER) == 0) {
        cursor_shapes_.reset();
        cursor_surface_.reset();
        cursor_picture_.reset();
        pointer_.reset();
        pointer_left();
    } else if (pointer_ == nullptr) {
        pointer_.reset(wl_seat_get_pointer(seat_.get()));
        wl_pointer_add_listener(pointer_.get(), &Events::pointer, this);
        if (auto *manager = internal_.manager<wp_cursor_shape_manager_v1>()) {
            cursor_shapes_.reset(wp_cursor_shape_manager_v1_get_pointer(manager, pointer_.get()));
        }
    }
    if ((capabilities & WL_SEAT_CAPABILITY_TOUCH) == 0) {
        touch_.reset();
        touch_cancelled();
    } else if (touch_ == nullptr) {
        touch_.reset(wl_seat_get_touch(seat_.get()));
        wl_touch_add_listener(touch_.get(), &Events::touch, this);
    }
    update_keyboard();
    if (had_keyboard != has_keyboard_) {
        internal_.connection.on_keyboard_changed.emit();
    }
}

void Seat::want_keyboard(bool wanted) {
    if (std::exchange(keyboard_wanted_, wanted) != wanted) {
        update_keyboard();
    }
}

void Seat::update_keyboard() {
    // On-screen keyboards need no real one.
    if (!keyboard_wanted_) {
        text_input_.reset();
        text_surface_ = text_window_ = nullptr;
        text_commits_ = 0;
        text_enabled_ = preedit_shown_ = false;
        edit_ = {};
    } else if (text_input_ == nullptr) {
        if (auto *manager = internal_.manager<zwp_text_input_manager_v3>()) {
            text_input_.reset(zwp_text_input_manager_v3_get_text_input(manager, seat_.get()));
            zwp_text_input_v3_add_listener(text_input_.get(), &Events::text_input, this);
        }
    }
    if (!keyboard_wanted_ || !has_keyboard_) {
        keyboard_.reset();
        keymap_.reset();
        focus(nullptr);
    } else if (keyboard_ == nullptr) {
        keyboard_.reset(wl_seat_get_keyboard(seat_.get()));
        wl_keyboard_add_listener(keyboard_.get(), &Events::keyboard, this);
    }
}

void Seat::forget(const Window &window) noexcept {
    if (pointer_window_ == &window) {
        pointer_window_ = nullptr;
    }
    if (keyboard_window_ == &window) {
        keyboard_window_ = nullptr;
        repeat_timer_.stop();
    }
    if (keyboard_surface_ == &window) {
        keyboard_surface_ = nullptr;
        keys_.reset();
    }
    if (left_surface_ == &window) {
        left_surface_ = nullptr;
    }
    if (text_window_ == &window) {
        text_window_ = nullptr;
        preedit_shown_ = false;
        edit_ = {};
    }
    if (text_surface_ == &window) {
        text_surface_ = nullptr;
        text_enabled_ = false;
    }
    std::erase_if(fingers_, [&](const Finger &finger) { return finger.window == &window; });
}

void Seat::leave() {
    pointer_left();
    touch_cancelled();
    focus(nullptr);
}

// Pointer

std::pair<double, double> Seat::in_content(const Window &window, wl_fixed_t x, wl_fixed_t y) {
    return {wl_fixed_to_double(x) - window.placed_around_.left,
            wl_fixed_to_double(y) - window.placed_around_.top};
}

void Seat::pointer_at(wl_fixed_t x, wl_fixed_t y) {
    if (pointer_window_ != nullptr) {
        std::tie(pointer_x_, pointer_y_) = in_content(*pointer_window_, x, y);
    }
}

void Seat::tell_pointer(PointerEvent &event) {
    if (pointer_window_ != nullptr) {
        event.x = pointer_x_;
        event.y = pointer_y_;
        pointer_window_->owner_.pointer(event);
    }
}

void Seat::pointer_left() {
    scrolled_ = false;
    scroll_ = {};
    cursor_picture_.reset();
    cursor_surface_.reset();
    if (auto *window = std::exchange(pointer_window_, nullptr)) {
        window->owner_.pointer(
            {.kind = PointerEvent::Kind::leave, .x = pointer_x_, .y = pointer_y_});
    }
}

void Seat::cursor_changed(const Window &window) {
    if (pointer_window_ == &window) {
        apply_cursor();
    }
}

void Seat::apply_cursor() {
    if (pointer_window_ == nullptr || pointer_ == nullptr) {
        return;
    }
    const auto cursor = pointer_window_->cursor_;
    if (cursor == Cursor::none) {
        wl_pointer_set_cursor(pointer_.get(), pointer_serial_, nullptr, 0, 0);
    } else if (cursor_shapes_ != nullptr) {
        wp_cursor_shape_device_v1_set_shape(cursor_shapes_.get(), pointer_serial_,
                                            static_cast<std::uint32_t>(cursor));
    } else {
        draw_cursor();
    }
}

void Seat::draw_cursor() {
    const int scale = std::clamp(static_cast<int>(std::ceil(pointer_window_->scale())), 1, 8);
    auto image = find_cursor(pointer_window_->cursor_, scale);
    if (!image) {
        image = find_cursor(Cursor::normal, scale);
    }
    if (!image) {
        return; // The compositor's own cursor stays.
    }
    // A buffer must have a multiple of its scale on each side.
    const int whole = image->size.width % scale == 0 && image->size.height % scale == 0 ? scale : 1;
    auto picture = picture_buffer(internal_.connection, image->size, image->pixels.data());
    if (picture == nullptr) {
        return;
    }
    if (cursor_surface_ == nullptr) {
        cursor_surface_.reset(wl_compositor_create_surface(internal_.compositor.get()));
    }
    auto *surface = cursor_surface_.get();
    wl_surface_set_buffer_scale(surface, whole);
    wl_surface_attach(surface, picture.get(), 0, 0);
    wl_surface_damage_buffer(surface, 0, 0, image->size.width, image->size.height);
    wl_surface_commit(surface);
    wl_pointer_set_cursor(pointer_.get(), pointer_serial_, surface, image->hot_x / whole,
                          image->hot_y / whole);
    cursor_picture_ = std::move(picture);
}

// Touch

void Seat::touch_cancelled() {
    while (!fingers_.empty()) {
        auto *window = fingers_.back().window;
        std::erase_if(fingers_, [&](const Finger &finger) { return finger.window == window; });
        window->owner_.touch({.kind = TouchEvent::Kind::cancel});
    }
}

// Keyboard

void Seat::keymap(std::uint32_t format, Fd fd, std::uint32_t size) {
    keymap_.reset();
    if (format == WL_KEYBOARD_KEYMAP_FORMAT_XKB_V1 && size <= keymap_limit) {
        keymap_ = std::move(fd);
        keymap_size_ = size;
    }
    if (keyboard_surface_ != nullptr) {
        // The layout was changed in the middle. Modifiers follow.
        load_keymap();
    }
}

void Seat::load_keymap() {
    repeat_timer_.stop();
    keys_.reset();
    told_state_.reset();
    if (!keymap_ || keymap_size_ == 0) {
        return;
    }
    // Reading behind the end of a file ends the program.
    struct stat file{};
    if (fstat(keymap_.get(), &file) != 0 || file.st_size < off_t{keymap_size_}) {
        return internal_.problem({"The compositor has sent only a part of the keyboard layout", 0});
    }
    auto *data = mmap(nullptr, keymap_size_, PROT_READ, MAP_PRIVATE, keymap_.get(), 0);
    if (data == MAP_FAILED) {
        return internal_.problem(
            {"The keyboard layout from the compositor cannot be opened", errno});
    }
    const auto *text = static_cast<const char *>(data);
    auto keys = Keyboard::create({text, strnlen(text, keymap_size_)});
    munmap(data, keymap_size_);
    if (!keys) {
        return internal_.problem(std::move(keys.error()));
    }
    keys_ = std::move(*keys);
}

bool Seat::others_focus(const Window *window) const noexcept {
    return std::ranges::any_of(internal_.seats, [&](const auto &seat) {
        return seat.get() != this && seat->keyboard_window_ == window;
    });
}

bool Seat::has_keyboard(const Window &window) const noexcept {
    const auto *at = keyboard_surface_;
    while (at != nullptr && at != &window) {
        const auto *popup = dynamic_cast<const Popup *>(at);
        at = popup != nullptr ? popup->parent() : nullptr;
    }
    return at != nullptr;
}

// Owners hear of it before the loop sleeps. When the compositor moves the
// keyboard to a popup that has the keys already, nothing changes for them.
void Seat::keyboard_left() {
    left_surface_ = std::exchange(keyboard_surface_, nullptr);
    repeat_timer_.stop();
    keys_.reset();
    internal_.keyboards_changed();
}

void Seat::focus(Window *window) {
    if (window != nullptr && window == left_surface_) {
        route_keys(); // it was really gone for a moment
        window = left_surface_;
    }
    left_surface_ = nullptr;
    if (std::exchange(keyboard_surface_, window) != window) {
        repeat_timer_.stop();
        if (window == nullptr) {
            keys_.reset();
        } else {
            load_keymap();
        }
    }
    route_keys();
}

void Seat::route_keys() {
    route_text();
    auto *window = keyboard_surface_ != nullptr ? &keyboard_surface_->key_target() : nullptr;
    auto *previous = std::exchange(keyboard_window_, window);
    if (previous == window) {
        return;
    }
    repeat_timer_.stop();
    // The new owner has to hear of the state, even if it is the same.
    const bool known = told_state_.has_value();
    told_state_.reset();
    if (keys_ != nullptr) {
        keys_->reset_compose();
    }
    // With several seats, a window has the focus as long as one of them is there.
    if (previous != nullptr && !others_focus(previous)) {
        previous->owner_.keyboard_focus(false);
    }
    // That may have hidden the new one.
    if (window != nullptr && keyboard_window_ == window && !others_focus(window)) {
        window->owner_.keyboard_focus(true);
    }
    if (known && keys_ != nullptr && !told_state_) {
        tell_state();
    }
}

void Seat::key(std::uint32_t serial, std::uint32_t time, std::uint32_t key, bool pressed) {
    route_keys(); // a popup may have come or gone since the last key
    if (keys_ != nullptr && pressed && repeat_rate_ > 0 && keys_->repeats(key)) {
        repeat_key_ = key;
        repeat_serial_ = serial;
        repeat_time_ = time;
        repeat_timer_.start(std::chrono::milliseconds(repeat_delay_));
    } else if (!pressed && key == repeat_key_) {
        repeat_timer_.stop();
    }
    KeyEvent event{.pressed = pressed, .time = time, .key = key, .action = action(serial)};
    tell_key(event);
}

void Seat::repeat() {
    const auto pause = std::chrono::nanoseconds(std::chrono::seconds(1)) / repeat_rate_;
    repeat_timer_.start(pause);
    KeyEvent event{.pressed = true,
                   .repeated = true,
                   .time = repeat_time_,
                   .key = repeat_key_,
                   .action = action(repeat_serial_)};
    tell_key(event);
}

void Seat::tell_key(KeyEvent &event) {
    if (keyboard_window_ == nullptr) {
        return;
    }
    // A copy, because the owner may give up the keyboard while it reads this.
    std::string text;
    if (keys_ != nullptr) {
        text = keys_->translate(event, keyboard_window_->composes());
    }
    event.text = text;
    keyboard_window_->owner_.key(event);
    // It may be part of a password.
    explicit_bzero(text.data(), text.size());
}

void Seat::tell_state() {
    auto state = keys_->state();
    if (keyboard_window_ != nullptr && told_state_ != state) {
        told_state_ = state;
        keyboard_window_->owner_.keyboard_state(state);
    }
}

// Input methods

void Seat::text_field_changed(const Window &window) {
    if (text_window_ != &window) {
        return;
    }
    if (keys_ != nullptr && !window.text_field_) {
        keys_->reset_compose();
    }
    if (telling_edit_) {
        text_outdated_ = true;
    } else {
        send_text_field();
    }
}

void Seat::route_text() {
    auto *window = text_surface_ != nullptr ? &text_surface_->key_target() : nullptr;
    auto *previous = std::exchange(text_window_, window);
    if (previous == window) {
        return;
    }
    // It starts over in the other window.
    edit_ = {};
    const bool unfinished = std::exchange(preedit_shown_, false);
    if (std::exchange(text_enabled_, false)) {
        zwp_text_input_v3_disable(text_input_.get());
        zwp_text_input_v3_commit(text_input_.get());
        ++text_commits_;
    }
    send_text_field();
    if (unfinished && previous != nullptr) {
        previous->owner_.edit_text({});
    }
}

void Seat::send_text_field() {
    text_outdated_ = false;
    if (text_window_ == nullptr || text_input_ == nullptr) {
        return;
    }
    auto *input = text_input_.get();
    const auto &field = text_window_->text_field_;
    if (!field) {
        if (std::exchange(text_enabled_, false)) {
            zwp_text_input_v3_disable(input);
            zwp_text_input_v3_commit(input);
            ++text_commits_;
        }
        return;
    }
    if (!std::exchange(text_enabled_, true)) {
        zwp_text_input_v3_enable(input);
    }
    const bool secret =
        field->purpose == TextField::Purpose::password || field->purpose == TextField::Purpose::pin;
    if (!secret) {
        const auto [text, cursor, selection] = excerpt(*field);
        zwp_text_input_v3_set_surrounding_text(input, text.c_str(), cursor, selection);
        zwp_text_input_v3_set_text_change_cause(
            input, telling_edit_ ? ZWP_TEXT_INPUT_V3_CHANGE_CAUSE_INPUT_METHOD
                                 : ZWP_TEXT_INPUT_V3_CHANGE_CAUSE_OTHER);
    }
    std::uint32_t hint = ZWP_TEXT_INPUT_V3_CONTENT_HINT_NONE;
    if (secret) {
        hint |= ZWP_TEXT_INPUT_V3_CONTENT_HINT_HIDDEN_TEXT |
                ZWP_TEXT_INPUT_V3_CONTENT_HINT_SENSITIVE_DATA;
    }
    if (field->multiline) {
        hint |= ZWP_TEXT_INPUT_V3_CONTENT_HINT_MULTILINE;
    }
    zwp_text_input_v3_set_content_type(input, hint, static_cast<std::uint32_t>(field->purpose));
    auto area = field->cursor_area;
    // It counts from the surface that has the input method.
    for (const auto *window = text_window_; window != text_surface_;) {
        const auto &popup = static_cast<const Popup &>(*window);
        const auto *parent = popup.parent();
        // The place of a popup is that of its content, in the content of another
        // popup or in the whole of a bar.
        const auto from = parent->shell_surface() != nullptr ? parent->around() : Margins{};
        area.x += from.left + popup.x() - popup.around().left;
        area.y += from.top + popup.y() - popup.around().top;
        window = parent;
    }
    zwp_text_input_v3_set_cursor_rectangle(input, area.x, area.y, area.width, area.height);
    zwp_text_input_v3_commit(input);
    ++text_commits_;
}

void Seat::text_done(std::uint32_t serial) {
    const auto pending = std::exchange(edit_, {});
    if (text_window_ == nullptr || !text_enabled_) {
        return;
    }
    TextEdit edit{.delete_before = pending.delete_before,
                  .delete_after = pending.delete_after,
                  .insert = pending.insert,
                  .preedit = pending.preedit,
                  .preedit_begin = -1,
                  .preedit_end = -1};
    const auto inside = [&](int offset) {
        const auto place = static_cast<std::size_t>(offset);
        return offset >= 0 && place <= pending.preedit.size() &&
               (place == pending.preedit.size() || !continues(pending.preedit[place]));
    };
    if (inside(pending.preedit_begin) && inside(pending.preedit_end)) {
        edit.preedit_begin = pending.preedit_begin;
        edit.preedit_end = pending.preedit_end;
    }
    const bool had_preedit = std::exchange(preedit_shown_, !pending.preedit.empty());
    telling_edit_ = true;
    if (had_preedit || preedit_shown_ || !pending.insert.empty() || pending.delete_before != 0 ||
        pending.delete_after != 0) {
        text_window_->owner_.edit_text(edit);
    }
    // An input method that has not seen our last change yet must not get an
    // answer to its old state.
    if (text_outdated_ && serial == text_commits_) {
        send_text_field();
    }
    telling_edit_ = false;
}

} // namespace minnow::wayland
