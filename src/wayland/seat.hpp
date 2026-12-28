#pragma once

#include "wayland/internal.hpp"
#include "wayland/keyboard.hpp"

#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace minnow::wayland {

// The surrounding text that fits into a message, with the offsets moved along.
struct Excerpt {
    std::string text;
    int cursor = 0, selection = 0;
};
Excerpt excerpt(const TextField &field);

// One user's keyboard, pointer and touchscreen. Finds out which window an event
// belongs to and tells its owner. An owner may hide or destroy any window in
// reply, so telling is always the last thing that happens.
class Seat {
  public:
    Seat(Connection::Internal &internal, std::uint32_t name, wl_seat *seat);

    std::uint32_t name() const noexcept { return name_; }
    wl_seat *object() const noexcept { return seat_.get(); }

    bool has_keyboard() const noexcept { return has_keyboard_; }
    // A keyboard is only asked for while a window can use it.
    void want_keyboard(bool wanted);
    // Popups that take the keys of other windows have come or gone.
    void route_keys();
    // Whether the compositor sends keys to it or to one of its popups.
    bool has_keyboard(const Window &window) const noexcept;
    // The window is being hidden.
    void forget(const Window &window) noexcept;
    // The seat was removed. Its windows get to know.
    void leave();
    void cursor_changed(const Window &window);
    void text_field_changed(const Window &window);

  private:
    struct Events;

    void capabilities(std::uint32_t capabilities);
    void update_keyboard();
    UserAction action(std::uint32_t serial) const noexcept { return {name_, serial}; }

    static std::pair<double, double> in_content(const Window &window, wl_fixed_t x, wl_fixed_t y);
    void pointer_at(wl_fixed_t x, wl_fixed_t y);
    void tell_pointer(PointerEvent &event);
    void pointer_left();
    void apply_cursor();
    void draw_cursor();

    void keymap(std::uint32_t format, Fd fd, std::uint32_t size);
    void load_keymap();
    void focus(Window *window);
    void keyboard_left();
    void route_text();
    void key(std::uint32_t serial, std::uint32_t time, std::uint32_t key, bool pressed);
    void repeat();
    void tell_key(KeyEvent &event);
    void tell_state();
    bool others_focus(const Window *window) const noexcept;

    void touch_cancelled();

    void send_text_field();
    void text_done(std::uint32_t serial);

    Connection::Internal &internal_;
    const std::uint32_t name_;
    bool has_keyboard_ = false, keyboard_wanted_ = false;
    Owned<wl_seat> seat_;

    Owned<wl_pointer> pointer_;
    Owned<wp_cursor_shape_device_v1> cursor_shapes_;
    Owned<wl_surface> cursor_surface_; // only without cursor_shapes_
    Owned<wl_buffer> cursor_picture_;
    Window *pointer_window_ = nullptr;
    std::uint32_t pointer_serial_ = 0;
    bool scrolled_ = false;
    double pointer_x_ = 0, pointer_y_ = 0;
    PointerEvent scroll_; // collected until the end of the pointer frame

    Owned<wl_keyboard> keyboard_;
    Window *keyboard_surface_ = nullptr; // where the compositor sends keys
    Window *left_surface_ = nullptr;     // where it did before that
    Window *keyboard_window_ = nullptr;  // that or a popup of it, which gets them
    Fd keymap_;
    std::uint32_t keymap_size_ = 0;
    std::unique_ptr<Keyboard> keys_; // only with the focus
    std::optional<KeyboardState> told_state_;
    int repeat_rate_ = 25, repeat_delay_ = 600;
    std::uint32_t repeat_key_ = 0, repeat_serial_ = 0, repeat_time_ = 0;
    Loop::Timer repeat_timer_;

    struct Finger {
        std::int32_t id;
        Window *window;
        double x, y;
    };
    Owned<wl_touch> touch_;
    std::vector<Finger> fingers_;

    Owned<zwp_text_input_v3> text_input_;
    Window *text_surface_ = nullptr; // the same two for input methods
    Window *text_window_ = nullptr;
    std::uint32_t text_commits_ = 0;
    bool text_enabled_ = false;
    bool preedit_shown_ = false;
    bool telling_edit_ = false; // changes now come from the input method
    bool text_outdated_ = false;
    struct PendingEdit {
        std::uint32_t delete_before = 0, delete_after = 0;
        std::string insert, preedit;
        int preedit_begin = 0, preedit_end = 0;
    } edit_;
};

} // namespace minnow::wayland
