#include "shell/placement.hpp"

#include "shell/convert.hpp"

#include <algorithm>
#include <cmath>
#include <optional>

namespace minnow::shell {
namespace {

using wayland::Size;

int whole(double length) {
    return static_cast<int>(std::lround(std::clamp(length, -16384.0, 16384.0)));
}

int side(double length) {
    return std::max(whole(length), 1);
}

wayland::Layer to_wayland(api::Layer layer) {
    switch (layer) {
    case api::Layer::background:
        return wayland::Layer::background;
    case api::Layer::bottom:
        return wayland::Layer::bottom;
    case api::Layer::top:
        break;
    case api::Layer::overlay:
        return wayland::Layer::overlay;
    }
    return wayland::Layer::top;
}

wayland::KeyboardMode to_wayland(api::KeyboardMode mode) {
    switch (mode) {
    case api::KeyboardMode::none:
        break;
    case api::KeyboardMode::on_click:
        return wayland::KeyboardMode::on_demand;
    case api::KeyboardMode::always:
        return wayland::KeyboardMode::exclusive;
    }
    return wayland::KeyboardMode::none;
}

wayland::LayerWindow::Options common(const auto &options) {
    return {.layer = to_wayland(options.layer),
            .margins = {.top = whole(options.margin.top),
                        .right = whole(options.margin.right),
                        .bottom = whole(options.margin.bottom),
                        .left = whole(options.margin.left)},
            .keyboard = to_wayland(options.keyboard)};
}

// What is left of the monitor between the margins.
Size inside(Size room, const wayland::Margins &margins) {
    return {std::max(room.width - margins.left - margins.right, 1),
            std::max(room.height - margins.top - margins.bottom, 1)};
}

// The size that is given, and that of the content for the rest.
Size measured(const std::optional<double> &width, const std::optional<double> &height, Size room,
              const Measure &measure) {
    if (width) {
        room.width = side(*width);
    }
    if (width && height) {
        return {room.width, side(*height)};
    }
    const auto content = measure(room);
    return {width ? room.width : content.width, height ? side(*height) : content.height};
}

} // namespace

wayland::LayerWindow::Options place(const api::BarOptions &bar, Size room, const Measure &measure) {
    using Position = api::BarPosition;
    auto options = common(bar);
    const bool level = bar.position == Position::top || bar.position == Position::bottom;
    options.anchors = {.top = bar.position != Position::bottom,
                       .bottom = bar.position != Position::top,
                       .left = bar.position != Position::right,
                       .right = bar.position != Position::left};
    const auto &given = level ? bar.height : bar.width;
    auto &thickness = level ? options.size.height : options.size.width;
    if (given) {
        thickness = side(*given);
    } else {
        const auto content = measure(inside(room, options.margins));
        thickness = level ? content.height : content.width;
    }
    if (bar.reserve) {
        // The compositor adds the margin at the edge, but not the one on the
        // other side of the bar.
        const auto &margins = options.margins;
        const int behind = bar.position == Position::top      ? margins.bottom
                           : bar.position == Position::bottom ? margins.top
                           : bar.position == Position::left   ? margins.right
                                                              : margins.left;
        options.reserve = std::max(thickness + behind, 0);
    }
    return options;
}

wayland::LayerWindow::Options place(const api::PanelOptions &panel, Size room,
                                    const Measure &measure) {
    using Position = api::PanelPosition;
    auto options = common(panel);
    const auto at = [&](Position a, Position b, Position c) {
        return panel.position == a || panel.position == b || panel.position == c;
    };
    auto &anchors = options.anchors;
    anchors = {.top = at(Position::top, Position::top_left, Position::top_right),
               .bottom = at(Position::bottom, Position::bottom_left, Position::bottom_right),
               .left = at(Position::left, Position::top_left, Position::bottom_left),
               .right = at(Position::right, Position::top_right, Position::bottom_right)};
    const bool level = anchors.top || anchors.bottom;

    const bool wide = panel.width && panel.width->fill;
    const bool tall = panel.height && panel.height->fill;
    const auto free = inside(room, options.margins);
    const auto given = [](const std::optional<api::Length> &length, int all) {
        return !length ? std::nullopt
                       : std::optional(length->fill ? static_cast<double>(all) : length->pixels);
    };
    options.size =
        measured(given(panel.width, free.width), given(panel.height, free.height), free, measure);
    if (wide) {
        anchors.left = anchors.right = true;
        options.size.width = 0;
    }
    if (tall) {
        anchors.top = anchors.bottom = true;
        options.size.height = 0;
    }
    if (panel.reserve) {
        options.reserve = level ? options.size.height : options.size.width;
    } else if (wide && tall) {
        options.reserve = -1; // it fills the monitor, so bars do not push it aside
    }
    return options;
}

wayland::Margins whole_pixels(const wayland::Margins &room, double scale) {
    constexpr int most = 10;
    int step = 1;
    while (step <= most && std::abs(step * scale - std::round(step * scale)) > 0.001) {
        ++step;
    }
    const auto side = [&](int length) {
        return step > most ? length : (length + step - 1) / step * step;
    };
    return {.top = side(room.top),
            .right = side(room.right),
            .bottom = side(room.bottom),
            .left = side(room.left)};
}

wayland::Margins shadow_room(const std::optional<api::Edges> &given, const ui::Tree &tree) {
    const auto room = [&](const auto &edges) {
        const auto side = [](double length) {
            constexpr double most = 1000; // a larger window would only cost memory
            return static_cast<int>(std::ceil(std::clamp(length, 0.0, most)));
        };
        return whole_pixels({.top = side(edges.top),
                             .right = side(edges.right),
                             .bottom = side(edges.bottom),
                             .left = side(edges.left)},
                            static_cast<double>(tree.scale()));
    };
    return given ? room(*given) : room(tree.shadow_reach());
}

wayland::LayerWindow::Options place(const api::MistakesOptions &message, Size room,
                                    const Measure &measure) {
    return place(api::PanelOptions{.position = message.position,
                                   .monitor = message.monitor,
                                   .margin = message.margin,
                                   .layer = message.layer},
                 room, measure);
}

Size window_size(const api::WindowOptions &window, Size room, const Measure &measure) {
    return measured(window.width, window.height, room, measure);
}

Side inward(api::BarPosition position) {
    switch (position) {
    case api::BarPosition::top:
        break;
    case api::BarPosition::bottom:
        return Side::top;
    case api::BarPosition::left:
        return Side::right;
    case api::BarPosition::right:
        return Side::left;
    }
    return Side::bottom;
}

wayland::Popup::Options place(const api::PopupOptions &popup, const paint::Rect &element,
                              Side inward, Size room, const Measure &measure) {
    auto side = inward;
    switch (popup.side) {
    case api::PopupSide::auto_:
        break;
    case api::PopupSide::top:
        side = Side::top;
        break;
    case api::PopupSide::bottom:
        side = Side::bottom;
        break;
    case api::PopupSide::left:
        side = Side::left;
        break;
    case api::PopupSide::right:
        side = Side::right;
        break;
    }
    return popup_beside(element, side, popup.distance,
                        measured(popup.width, popup.height, room, measure));
}

wayland::Popup::Options popup_beside(const paint::Rect &element, Side side, double distance,
                                     Size size) {
    using To = wayland::Popup::Side;
    const int space = whole(distance);
    wayland::Popup::Options options{.size = size, .anchor = around(element)};
    switch (side) {
    case Side::top:
        options.attach = options.extend = To::top;
        options.offset_y = -space;
        break;
    case Side::bottom:
        options.attach = options.extend = To::bottom;
        options.offset_y = space;
        break;
    case Side::left:
        options.attach = options.extend = To::left;
        options.offset_x = -space;
        break;
    case Side::right:
        options.attach = options.extend = To::right;
        options.offset_x = space;
        break;
    }
    return options;
}

} // namespace minnow::shell
