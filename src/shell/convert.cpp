#include "shell/convert.hpp"

#include <array>
#include <cmath>
#include <linux/input-event-codes.h>
#include <string>

namespace minnow::shell {

wayland::Area around(const paint::Rect &rect) noexcept {
    const auto left = std::floor(rect.x);
    const auto top = std::floor(rect.y);
    return {static_cast<int>(left), static_cast<int>(top),
            static_cast<int>(std::ceil(rect.x + rect.width) - left),
            static_cast<int>(std::ceil(rect.y + rect.height) - top)};
}

wayland::Cursor to_wayland(ui::Cursor cursor) noexcept {
    using From = ui::Cursor;
    using To = wayland::Cursor;
    switch (cursor) {
    case From::default_:
        return To::normal;
    case From::none:
        return To::none;
    case From::pointer:
        return To::pointer;
    case From::text:
        return To::text;
    case From::vertical_text:
        return To::vertical_text;
    case From::crosshair:
        return To::crosshair;
    case From::move:
        return To::move;
    case From::grab:
        return To::grab;
    case From::grabbing:
        return To::grabbing;
    case From::not_allowed:
        return To::not_allowed;
    case From::no_drop:
        return To::no_drop;
    case From::copy:
        return To::copy;
    case From::alias:
        return To::alias;
    case From::wait:
        return To::wait;
    case From::progress:
        return To::progress;
    case From::help:
        return To::help;
    case From::context_menu:
        return To::context_menu;
    case From::cell:
        return To::cell;
    case From::all_scroll:
        return To::all_scroll;
    case From::zoom_in:
        return To::zoom_in;
    case From::zoom_out:
        return To::zoom_out;
    case From::ew_resize:
        return To::ew_resize;
    case From::ns_resize:
        return To::ns_resize;
    case From::nesw_resize:
        return To::nesw_resize;
    case From::nwse_resize:
        return To::nwse_resize;
    case From::col_resize:
        return To::col_resize;
    case From::row_resize:
        return To::row_resize;
    }
    return To::normal;
}

ui::Button to_button(std::uint32_t code) noexcept {
    switch (code) {
    case BTN_LEFT:
        return ui::Button::left;
    case BTN_RIGHT:
        return ui::Button::right;
    case BTN_MIDDLE:
        return ui::Button::middle;
    case BTN_SIDE:
    case BTN_BACK:
        return ui::Button::back;
    case BTN_EXTRA:
    case BTN_FORWARD:
        return ui::Button::forward;
    default:
        return ui::Button::other;
    }
}

ui::Modifiers to_ui(const wayland::Modifiers &modifiers) noexcept {
    return {.shift = modifiers.shift,
            .control = modifiers.control,
            .alt = modifiers.alt,
            .super = modifiers.super};
}

ui::ScrollInput to_scroll(const wayland::PointerEvent &event) noexcept {
    return {.delta = to_point(event.scroll_x, event.scroll_y),
            .notches = to_point(event.wheel_x / 120.0, event.wheel_y / 120.0),
            .finished = event.stopped};
}

ui::KeyInput to_key(const wayland::KeyEvent &event) noexcept {
    // Shortcuts work on layouts without Latin letters too.
    const bool shortcut = event.modifiers.control || event.modifiers.alt || event.modifiers.super;
    return {.key = static_cast<ui::Key>(shortcut ? event.shortcut : event.symbol),
            .text = event.text,
            .modifiers = to_ui(event.modifiers),
            .repeat = event.repeated};
}

wayland::TextField to_field(const ui::TextInput &input) {
    return {.text = std::string(input.text),
            .cursor = static_cast<int>(input.cursor),
            .selection = static_cast<int>(input.anchor),
            .cursor_area = around(input.caret)};
}

} // namespace minnow::shell
