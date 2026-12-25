#include "shell/config_view.hpp"

#include "shell/convert.hpp"

#include <algorithm>
#include <cmath>
#include <type_traits>
#include <utility>
#include <variant>

namespace minnow::shell {
namespace {

using script::WindowKind;
using wayland::Size;

int whole(double length) {
    return static_cast<int>(std::lround(std::clamp(length, -16384.0, 16384.0)));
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

wayland::Margins to_wayland(const api::Edges &edges) {
    return {.top = whole(edges.top),
            .right = whole(edges.right),
            .bottom = whole(edges.bottom),
            .left = whole(edges.left)};
}

// Bars and panels.
class LayerView final : public ConfigView {
  public:
    LayerView(Screen &screen, ConfigViewOwner &owner, script::Window &window, std::string monitor)
        : ConfigView(screen, owner, window, std::move(monitor)) {
        auto layer = std::make_unique<wayland::LayerWindow>(screen.connection(), *this,
                                                            wayland::LayerWindow::Options{});
        layer_ = layer.get();
        set_window(std::move(layer));
    }

  private:
    using Options = wayland::LayerWindow::Options;

    bool arrange() override {
        if (!described()) {
            return false;
        }
        const auto before = layer_->options();
        const auto now = std::visit([&](const auto &options) { return wanted(options); },
                                    described()->options());
        if (now == before) {
            return false;
        }
        check(layer_->change(now));
        return now.size != before.size || now.anchors != before.anchors;
    }

    Options common(const auto &options) const {
        return {.name = "minnow-" + described()->id(),
                .monitor = monitor(),
                .layer = to_wayland(options.layer),
                .margins = to_wayland(options.margin),
                .keyboard = to_wayland(options.keyboard)};
    }
    // What is left of the monitor between the margins.
    Size limit(const wayland::Margins &margins) const {
        const auto [width, height] = room();
        return {std::max(width - margins.left - margins.right, 1),
                std::max(height - margins.top - margins.bottom, 1)};
    }

    Options wanted(const api::BarOptions &bar) {
        using Position = api::BarPosition;
        auto options = common(bar);
        const bool level = bar.position == Position::top || bar.position == Position::bottom;
        options.anchors = {.top = bar.position != Position::bottom,
                           .bottom = bar.position != Position::top,
                           .left = bar.position != Position::right,
                           .right = bar.position != Position::left};
        const auto &given = level ? bar.height : bar.width;
        auto &side = level ? options.size.height : options.size.width;
        if (given) {
            side = std::max(whole(*given), 1);
        } else {
            const auto content = content_size(limit(options.margins));
            side = level ? content.height : content.width;
        }
        if (bar.reserve) {
            // The compositor adds the margin at the edge, but not the one on the
            // other side of the bar.
            const auto &margins = options.margins;
            const int behind = bar.position == Position::top      ? margins.bottom
                               : bar.position == Position::bottom ? margins.top
                               : bar.position == Position::left   ? margins.right
                                                                  : margins.left;
            options.reserve = std::max(side + behind, 0);
        }
        return options;
    }

    Options wanted(const api::PanelOptions &panel) {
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
        if (panel.reserve) {
            const bool level = anchors.top || anchors.bottom;
            // Has to be known before the size, so that it can depend on it.
            options.reserve = level ? 2 : 1;
        }
        Size content;
        if (!panel.width || !panel.height) {
            auto most = limit(options.margins);
            if (panel.width && !panel.width->fill) {
                most.width = std::max(whole(panel.width->pixels), 1);
            }
            content = content_size(most);
        }
        const auto measure = [](const std::optional<api::Length> &length, int from_content,
                                bool &first, bool &second) {
            if (!length) {
                return from_content;
            }
            if (length->fill) {
                first = second = true;
                return 0;
            }
            return std::max(whole(length->pixels), 1);
        };
        options.size.width = measure(panel.width, content.width, anchors.left, anchors.right);
        options.size.height = measure(panel.height, content.height, anchors.top, anchors.bottom);
        if (options.reserve != 0) {
            options.reserve = options.reserve == 2 ? options.size.height : options.size.width;
        } else if (options.size == Size{}) {
            // It fills the monitor, so bars do not push it aside.
            options.reserve = -1;
        }
        layer_->set_input_area(panel.click_through ? std::optional(std::vector<wayland::Area>{})
                                                   : std::nullopt);
        return options;
    }

    // Other kinds have other classes.
    Options wanted(const api::PopupOptions & /*options*/) { return layer_->options(); }
    Options wanted(const api::WindowOptions & /*options*/) { return layer_->options(); }

    void escaped() override {
        const auto *panel =
            described() ? std::get_if<api::PanelOptions>(&described()->options()) : nullptr;
        if (panel && panel->close_on_escape) {
            described()->dismiss();
        }
    }
    bool closes_outside() const {
        const auto *panel =
            described() ? std::get_if<api::PanelOptions>(&described()->options()) : nullptr;
        return panel && panel->close_on_click_outside;
    }
    void clicked_outside(View & /*where*/, const ui::Node * /*element*/) override {
        if (closes_outside()) {
            described()->dismiss();
        }
    }
    void keyboard_lost() override {
        if (closes_outside()) {
            described()->dismiss();
        }
    }

    wayland::LayerWindow *layer_ = nullptr;
};

// Whether a node is an element or inside of it.
bool within(const ui::Node *node, const ui::Node *element) {
    while (node && node != element) {
        node = node->parent();
    }
    return node && element;
}

class PopupView final : public ConfigView {
  public:
    PopupView(Screen &screen, ConfigViewOwner &owner, script::Window &window, View &parent)
        : ConfigView(screen, owner, window, parent.monitor()), parent_(parent) {
        auto popup = std::make_unique<wayland::Popup>(
            parent.window(), *this, wayland::Popup::Options{.grab = screen.user_action()});
        popup_ = popup.get();
        set_window(std::move(popup));
    }

  private:
    Side side(api::PopupSide wanted) const {
        switch (wanted) {
        case api::PopupSide::auto_:
            break;
        case api::PopupSide::top:
            return Side::top;
        case api::PopupSide::bottom:
            return Side::bottom;
        case api::PopupSide::left:
            return Side::left;
        case api::PopupSide::right:
            return Side::right;
        }
        const auto *parent = dynamic_cast<const ConfigView *>(&parent_);
        const auto *bar = parent && parent->described()
                              ? std::get_if<api::BarOptions>(&parent->described()->options())
                              : nullptr;
        if (bar) {
            switch (bar->position) {
            case api::BarPosition::top:
                break;
            case api::BarPosition::bottom:
                return Side::top;
            case api::BarPosition::left:
                return Side::right;
            case api::BarPosition::right:
                return Side::left;
            }
        }
        return Side::bottom;
    }

    bool arrange() override {
        if (!described()) {
            return false;
        }
        const auto &options = std::get<api::PopupOptions>(described()->options());
        if (const auto *element = described()->anchor(); element && element->shown()) {
            place_ = element->box();
        }
        auto limit = room();
        if (options.width) {
            limit.width = std::max(whole(*options.width), 1);
        }
        Size size;
        if (!options.width || !options.height) {
            size = content_size(limit);
        }
        size.width = options.width ? limit.width : size.width;
        size.height = options.height ? std::max(whole(*options.height), 1) : size.height;
        const auto before = popup_->options();
        auto now = popup_beside(place_, side(options.side), options.distance, size);
        now.grab = before.grab;
        if (now == before) {
            return false;
        }
        check(popup_->change(now));
        return now.size != before.size;
    }

    void dismiss() {
        if (described()) {
            described()->dismiss();
        }
    }
    void escaped() override { dismiss(); }
    // Clicks in other programs end the grab. Those in our own windows arrive as
    // usual, so they are looked at here.
    void clicked_outside(View &where, const ui::Node *element) override {
        for (const auto *view = &where; view;) {
            if (view == this) {
                return; // in a popup of this one
            }
            const auto *popup = dynamic_cast<const PopupView *>(view);
            view = popup ? &popup->parent_ : nullptr;
        }
        // A click on the button that opened it closes it by itself.
        if (described() && !within(element, described()->anchor())) {
            dismiss();
        }
    }

    View &parent_;
    paint::Rect place_{};
    wayland::Popup *popup_ = nullptr;
};

class ToplevelView final : public ConfigView {
  public:
    ToplevelView(Screen &screen, ConfigViewOwner &owner, script::Window &window)
        : ConfigView(screen, owner, window, {}) {
        auto toplevel = std::make_unique<wayland::Toplevel>(screen.connection(), *this,
                                                            wayland::Toplevel::Options{});
        toplevel_ = toplevel.get();
        set_window(std::move(toplevel));
    }

  private:
    bool arrange() override {
        if (!described()) {
            return false;
        }
        const auto &options = std::get<api::WindowOptions>(described()->options());
        auto now = toplevel_->options();
        now.title = options.title;
        now.app_id = "minnow";
        // The user decides on the size of a visible window.
        if (!toplevel_->visible() || !options.resizable) {
            Size size;
            if (!options.width || !options.height) {
                size = content_size(room());
            }
            now.size = {options.width ? std::max(whole(*options.width), 1) : size.width,
                        options.height ? std::max(whole(*options.height), 1) : size.height};
        }
        now.smallest = now.largest = options.resizable ? Size{} : now.size;
        check(toplevel_->change(now));
        return false;
    }
    void close_requested() override {
        if (described()) {
            described()->dismiss();
        }
    }

    wayland::Toplevel *toplevel_ = nullptr;
};

} // namespace

ConfigView::ConfigView(Screen &screen, ConfigViewOwner &owner, script::Window &window,
                       std::string monitor)
    : View(screen), owner_(&owner), described_(&window), monitor_(std::move(monitor)),
      kind_(window.kind()) {}

std::unique_ptr<ConfigView> ConfigView::create(Screen &screen, ConfigViewOwner &owner,
                                               script::Window &window, std::string monitor) {
    switch (window.kind()) {
    case WindowKind::bar:
    case WindowKind::panel:
        return std::make_unique<LayerView>(screen, owner, window, std::move(monitor));
    case WindowKind::popup: {
        const auto *element = window.anchor();
        auto *parent = element ? screen.find(element->tree()) : nullptr;
        return parent ? std::make_unique<PopupView>(screen, owner, window, *parent) : nullptr;
    }
    case WindowKind::window:
        break;
    }
    return std::make_unique<ToplevelView>(screen, owner, window);
}

void ConfigView::take_over(ConfigViewOwner &owner, script::Window &window) {
    owner_ = &owner;
    described_ = &window;
}

void ConfigView::check(const Result<void> &result) {
    if (!result) {
        owner_->view_failed(*this, result.error());
    }
}

Size ConfigView::content_size(Size limit) {
    const auto size = scene()->tree().content_size(static_cast<float>(limit.width),
                                                   static_cast<float>(limit.height));
    return {std::clamp(static_cast<int>(size.x), 1, limit.width),
            std::clamp(static_cast<int>(size.y), 1, limit.height)};
}

bool ConfigView::wants_blur() const {
    return described_ &&
           std::visit([](const auto &options) { return options.blur; }, described_->options());
}

} // namespace minnow::shell
