#pragma once

#include "api/ui.hpp"
#include "paint/canvas.hpp"
#include "ui/tree.hpp"
#include "wayland/window.hpp"

#include <cstdint>
#include <functional>
#include <optional>

// Where the windows of a config go, and how large they are.
namespace minnow::shell {

// How large the content is if there is this much room. Both sides are at least 1.
using Measure = std::function<wayland::Size(wayland::Size room)>;

// room: the size of the monitor. The caller fills in the name and the monitor.
wayland::LayerWindow::Options place(const api::BarOptions &bar, wayland::Size room,
                                    const Measure &measure);
wayland::LayerWindow::Options place(const api::PanelOptions &panel, wayland::Size room,
                                    const Measure &measure);
wayland::LayerWindow::Options place(const api::MistakesOptions &message, wayland::Size room,
                                    const Measure &measure);
// Rounds up to lengths that are whole real pixels, if there are such at this
// scale. Otherwise the content could be one pixel off.
wayland::Margins whole_pixels(const wayland::Margins &room, double scale);
// The room for the shadow of a window: what its config says, or else as much as
// the shadow needs.
wayland::Margins shadow_room(const std::optional<api::Edges> &given, const ui::Tree &tree);
// The size of a normal window when it opens.
wayland::Size window_size(const api::WindowOptions &window, wayland::Size room,
                          const Measure &measure);

enum class Side : std::uint8_t { top, bottom, left, right };

// element: what it belongs to, in logical pixels of its window. inward: the side
// that leads away from the edge of the screen, for popups of a bar.
wayland::Popup::Options place(const api::PopupOptions &popup, const paint::Rect &element,
                              Side inward, wayland::Size room, const Measure &measure);
Side inward(api::BarPosition position);
// Centered on one side of an element.
wayland::Popup::Options popup_beside(const paint::Rect &element, Side side, double distance,
                                     wayland::Size size);

} // namespace minnow::shell
