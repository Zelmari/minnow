#pragma once

#include "wayland/geometry.hpp"

#include <cstdint>
#include <string>
#include <string_view>

namespace minnow::wayland {

// Points at a click, key press or touch. The compositor asks for it before it
// lets a popup take over the input or hands out the right to focus a window.
struct UserAction {
    std::uint32_t seat = 0; // 0: none
    std::uint32_t serial = 0;
    bool operator==(const UserAction &) const = default;
};

// All positions are logical pixels from the top left of the content of the
// window, see Window::around(). Times are milliseconds from an unknown start,
// only good for comparing.
struct PointerEvent {
    enum class Kind : std::uint8_t { enter, move, leave, press, release, scroll };
    enum class Source : std::uint8_t { wheel, finger, continuous, wheel_tilt };

    Kind kind = Kind::move;
    double x = 0, y = 0;
    std::uint32_t time = 0;
    std::uint32_t button = 0; // BTN_LEFT and so on, from linux/input-event-codes.h
    UserAction action{};      // set for press and release

    // For scroll. Positive is down and right.
    Source source = Source::wheel;
    double scroll_x = 0, scroll_y = 0; // logical pixels
    // 120 for each click of a wheel. Wheels with a finer resolution send less
    // at a time. 0 for touchpads.
    int wheel_x = 0, wheel_y = 0;
    // The fingers have left the touchpad.
    bool stopped = false;
};

struct TouchEvent {
    // After cancel, all touches in the window are over and should do nothing.
    enum class Kind : std::uint8_t { down, move, up, cancel };

    Kind kind = Kind::move;
    std::int32_t id = 0; // tells fingers apart, used again after up
    double x = 0, y = 0;
    std::uint32_t time = 0;
    UserAction action{}; // set for down and up
};

struct Modifiers {
    bool shift = false, control = false, alt = false, super = false;
    bool caps_lock = false, num_lock = false;
    bool operator==(const Modifiers &) const = default;
};

// What somebody who cannot see what they type wants to know.
struct KeyboardState {
    bool caps_lock = false, num_lock = false;
    std::string layout{}; // such as "English (US)"
    int layouts = 0;      // how many there are to switch between
    bool operator==(const KeyboardState &) const = default;
};

struct KeyEvent {
    bool pressed = false;
    bool repeated = false; // pressed again because it is held down
    std::uint32_t time = 0;
    std::uint32_t key = 0; // the place on the keyboard: KEY_A and so on
    // What the key means in the current layout: XKB_KEY_Return and so on, from
    // xkbcommon-keysyms.h.
    std::uint32_t symbol = 0;
    // The same without modifiers, and from another layout if this one has no
    // Latin letters. Ctrl+C is XKB_KEY_c here on every layout.
    std::uint32_t shortcut = 0;
    // Text to insert, UTF-8. Empty for keys such as arrows and Return, and
    // while a dead key or compose sequence is unfinished.
    std::string_view text{};
    Modifiers modifiers{};
    UserAction action{};
};

// What an input method needs to know about the text field that has the focus.
struct TextField {
    enum class Purpose : std::uint8_t {
        normal,
        alpha,
        digits,
        number,
        phone,
        url,
        email,
        name,
        password,
        pin,
        date,
        time,
        datetime,
        terminal,
    };

    Purpose purpose = Purpose::normal;
    bool multiline = false;
    // The text around the cursor, and byte offsets in it. selection is the
    // other end of the selected text, or the same as cursor. Long text is
    // shortened. For passwords leave it empty.
    std::string text{};
    int cursor = 0, selection = 0;
    // Where the cursor is in the window, so suggestions can appear next to it.
    Area cursor_area{};

    bool operator==(const TextField &) const = default;
};

// A change from an input method. Do it in this order: remove the previous
// preedit, delete around the cursor, insert, show the new preedit.
struct TextEdit {
    std::uint32_t delete_before = 0, delete_after = 0; // bytes
    std::string_view insert{};
    // Unfinished text, shown underlined at the cursor and not yet part of the field.
    std::string_view preedit{};
    // The cursor or a highlight in the preedit. Both are -1 if it is hidden.
    int preedit_begin = 0, preedit_end = 0;
};

// The names are the ones from CSS, see cursor_name(). The numbers are those of
// wp_cursor_shape_v1.
enum class Cursor : std::uint8_t {
    none = 0,
    normal,
    context_menu,
    help,
    pointer,
    progress,
    wait,
    cell,
    crosshair,
    text,
    vertical_text,
    alias,
    copy,
    move,
    no_drop,
    not_allowed,
    grab,
    grabbing,
    e_resize,
    n_resize,
    ne_resize,
    nw_resize,
    s_resize,
    se_resize,
    sw_resize,
    w_resize,
    ew_resize,
    ns_resize,
    nesw_resize,
    nwse_resize,
    col_resize,
    row_resize,
    all_scroll,
    zoom_in,
    zoom_out,
};

// "default", "pointer", "ew-resize".
std::string_view cursor_name(Cursor cursor) noexcept;

} // namespace minnow::wayland
