#pragma once

#include "paint/canvas.hpp"
#include "ui/tree.hpp"
#include "wayland/geometry.hpp"
#include "wayland/input.hpp"

// The wayland and ui parts do not know each other. This is what lies between.
namespace minnow::shell {

inline wayland::Area to_wayland(const paint::Area &area) noexcept {
    return {area.x, area.y, area.width, area.height};
}
inline paint::Area to_paint(const wayland::Area &area) noexcept {
    return {area.x, area.y, area.width, area.height};
}
inline paint::Point to_point(double x, double y) noexcept {
    return {static_cast<float>(x), static_cast<float>(y)};
}
// Whole logical pixels around a rectangle.
wayland::Area around(const paint::Rect &rect) noexcept;

wayland::Cursor to_wayland(ui::Cursor cursor) noexcept;
ui::Button to_button(std::uint32_t code) noexcept;
ui::Modifiers to_ui(const wayland::Modifiers &modifiers) noexcept;
ui::ScrollInput to_scroll(const wayland::PointerEvent &event) noexcept;
ui::KeyInput to_key(const wayland::KeyEvent &event) noexcept;
wayland::TextField to_field(const ui::TextInput &input);

} // namespace minnow::shell
