#include "shell/config_view.hpp"

#include "shell/placement.hpp"

#include <algorithm>
#include <optional>
#include <utility>
#include <variant>

namespace minnow::shell {
namespace {

using script::WindowKind;
using wayland::Size;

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
    Options wanted(const auto &options) {
        if constexpr (requires { options.layer; }) {
            auto result = place(options, room(), measure());
            result.name = "minnow-" + described()->id();
            result.monitor = monitor();
            std::optional<api::Edges> given;
            if constexpr (requires { options.shadow_room; }) {
                given = options.shadow_room;
            }
            result.around = shadow_room(given, layer_->options().around);
            if constexpr (requires { options.click_through; }) {
                layer_->set_input_area(options.click_through
                                           ? std::optional(std::vector<wayland::Area>{})
                                           : std::nullopt);
            }
            return result;
        } else {
            return layer_->options(); // other kinds have other classes
        }
    }

    Side inward() const override {
        const auto *bar =
            described() ? std::get_if<api::BarOptions>(&described()->options()) : nullptr;
        return bar ? shell::inward(bar->position) : Side::bottom;
    }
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
    bool arrange() override {
        if (!described()) {
            return false;
        }
        if (const auto *element = described()->anchor(); element && element->shown()) {
            element_ = element->box();
        }
        const auto before = popup_->options();
        const auto &options = std::get<api::PopupOptions>(described()->options());
        auto now = place(options, element_, parent_.inward(), room(), measure());
        now.around = shadow_room(options.shadow_room, before.around);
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
    paint::Rect element_{};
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
            now.size = window_size(options, room(), measure());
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
    case WindowKind::mistakes: // see Notice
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

Measure ConfigView::measure() {
    return [this](Size room) { return content_size(*scene(), room); };
}

wayland::Margins ConfigView::shadow_room(const std::optional<api::Edges> &given,
                                         const wayland::Margins &before) const {
    auto room = shell::shadow_room(given, scene()->tree());
    if (!given && window().visible()) {
        // A shadow that fades out needs its room until the end.
        room = {.top = std::max(room.top, before.top),
                .right = std::max(room.right, before.right),
                .bottom = std::max(room.bottom, before.bottom),
                .left = std::max(room.left, before.left)};
    }
    return room;
}

bool ConfigView::wants_blur() const {
    return described_ &&
           std::visit([](const auto &options) { return options.blur; }, described_->options());
}

} // namespace minnow::shell
