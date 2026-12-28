#include "wayland/internal.hpp"
#include "wayland/seat.hpp"

#include <algorithm>

namespace minnow::wayland {
namespace {

Result<void> check(const Popup::Options &options) {
    if (options.size.empty() || options.size.width > side_limit ||
        options.size.height > side_limit) {
        return failure("The size of a popup must be between 1 and " + std::to_string(side_limit));
    }
    return {};
}

// The part of an area that lies in a window of this size, at least one pixel.
Area inside(const Area &area, Size size) noexcept {
    const auto along = [](int start, int length, int side) {
        const auto first = std::clamp(start, 0, std::max(side - 1, 0));
        const auto end = std::clamp<std::int64_t>(std::int64_t{start} + length, first + 1,
                                                  std::max(side, first + 1));
        return std::pair(first, static_cast<int>(end - first));
    };
    const auto [x, width] = along(area.x, area.width, size.width);
    const auto [y, height] = along(area.y, area.height, size.height);
    return {x, y, width, height};
}

} // namespace

struct Popup::Events {
    static void place(Popup &self, std::int32_t x, std::int32_t y, std::int32_t width,
                      std::int32_t height) {
        const Area place{x, y, width, height};
        if (std::exchange(self.place_, place) != place && self.text_field_) {
            // Input methods show their suggestions next to it.
            for (const auto &seat : self.connection().internal().seats) {
                seat->text_field_changed(self);
            }
        }
    }
    static void done(Popup &self) { self.close(); }
    static void configure(Popup &self, std::uint32_t serial) {
        const auto &place = self.place_;
        self.Window::configure(place.empty() ? self.options_.size : Size{place.width, place.height},
                               serial);
    }

    static constexpr xdg_popup_listener popup{
        .configure = Callback<place>::call,
        .popup_done = Callback<done>::call,
        .repositioned = ignore,
    };
    static constexpr xdg_surface_listener surface{.configure = Callback<configure>::call};
};

Popup::Popup(Window &parent, WindowOwner &owner, Options options)
    : Window(parent.connection(), owner), parent_(&parent), options_(options) {
    parent.popups_.push_back(this);
}

Popup::~Popup() {
    hide();
    if (parent_ != nullptr) {
        std::erase(parent_->popups_, this);
    }
}

Result<void> Popup::create_role() {
    if (auto valid = check(options_); !valid) {
        return valid;
    }
    auto &internal = connection().internal();
    if (internal.manager<xdg_wm_base>() == nullptr) {
        return internal.missing("A popup", Protocol::xdg_shell);
    }
    if (parent_ == nullptr || !parent_->visible()) {
        return failure("A popup can only be shown while its parent window is visible");
    }
    if (!parent_->can_have_popups()) {
        return failure("A window of the lock screen cannot have popups");
    }
    // Popups close in the opposite order.
    std::erase(parent_->popups_, this);
    parent_->popups_.push_back(this);
    if (parent_->mapped_) {
        attach_to_parent();
    }
    return {};
}

void Popup::attach_to_parent() {
    if (!visible() || std::exchange(attached_, true)) {
        return;
    }
    if (!borrow_keyboard()) {
        return create_popup();
    }
    // The grab keeps the keyboard where it is, so it has to be there before.
    waiting_ = std::make_shared<bool>();
    connection().after_sync([this, waiting = std::weak_ptr(waiting_)] {
        if (waiting.expired()) {
            return;
        }
        // Some compositors answer before they move the keyboard.
        connection().after_sync([this, waiting] {
            if (!waiting.expired()) {
                waiting_.reset();
                create_popup();
            }
        });
    });
}

void Popup::create_popup() {
    auto &internal = connection().internal();
    shell_surface_.reset(xdg_wm_base_get_xdg_surface(internal.manager<xdg_wm_base>(), surface()));
    xdg_surface_add_listener(shell_surface_.get(), &Events::surface, this);
    role_.reset(xdg_surface_get_popup(shell_surface_.get(), parent_->shell_surface(),
                                      make_positioner().get()));
    xdg_popup_add_listener(role_.get(), &Events::popup, this);
    if (auto *layer = parent_->layer_surface()) {
        zwlr_layer_surface_v1_get_popup(layer, role_.get());
    }
    if (options_.grab) {
        if (const auto *seat = internal.seat(options_.grab->seat)) {
            xdg_popup_grab(role_.get(), seat->object(), options_.grab->serial);
        }
    }
    changed();
}

Owned<xdg_positioner> Popup::make_positioner() const {
    Owned<xdg_positioner> result(
        xdg_wm_base_create_positioner(connection().internal().manager<xdg_wm_base>()));
    auto *positioner = result.get();
    const auto anchor = inside(options_.anchor, parent_->size());
    xdg_positioner_set_size(positioner, options_.size.width, options_.size.height);
    xdg_positioner_set_anchor_rect(positioner, anchor.x, anchor.y, anchor.width, anchor.height);
    xdg_positioner_set_anchor(positioner, static_cast<std::uint32_t>(options_.attach));
    xdg_positioner_set_gravity(positioner, static_cast<std::uint32_t>(options_.extend));
    xdg_positioner_set_offset(positioner, std::clamp(options_.offset_x, -side_limit, side_limit),
                              std::clamp(options_.offset_y, -side_limit, side_limit));
    std::uint32_t adjust = 0;
    if (options_.flip) {
        adjust |= XDG_POSITIONER_CONSTRAINT_ADJUSTMENT_FLIP_X |
                  XDG_POSITIONER_CONSTRAINT_ADJUSTMENT_FLIP_Y;
    }
    if (options_.slide) {
        adjust |= XDG_POSITIONER_CONSTRAINT_ADJUSTMENT_SLIDE_X |
                  XDG_POSITIONER_CONSTRAINT_ADJUSTMENT_SLIDE_Y;
    }
    if (options_.resize) {
        adjust |= XDG_POSITIONER_CONSTRAINT_ADJUSTMENT_RESIZE_X |
                  XDG_POSITIONER_CONSTRAINT_ADJUSTMENT_RESIZE_Y;
    }
    xdg_positioner_set_constraint_adjustment(positioner, adjust);
    if (xdg_positioner_get_version(positioner) >= XDG_POSITIONER_SET_REACTIVE_SINCE_VERSION) {
        xdg_positioner_set_reactive(positioner);
    }
    return result;
}

void Popup::destroy_role() noexcept {
    role_.reset();
    shell_surface_.reset();
    place_ = {};
    attached_ = false;
    waiting_.reset();
}

void Popup::acknowledge(std::uint32_t serial) {
    xdg_surface_ack_configure(shell_surface_.get(), serial);
}

bool Popup::wants_keyboard() const noexcept {
    return options_.keyboard || options_.grab || (parent_ != nullptr && parent_->wants_keyboard());
}

bool Popup::borrow_keyboard() {
    if (!options_.keyboard) {
        return false;
    }
    auto *root = parent_;
    while (const auto *popup = dynamic_cast<const Popup *>(root)) {
        root = popup->parent_;
    }
    return root != nullptr && root->lend_keyboard();
}

bool Popup::asks_first() const noexcept {
    return role_ != nullptr;
}

Result<void> Popup::change(Options options) {
    if (auto valid = check(options); !valid) {
        return valid;
    }
    options.grab = visible() ? options_.grab : options.grab;
    auto previous = std::exchange(options_, options);
    if (role_ == nullptr) {
        return {};
    }
    if (std::exchange(previous.keyboard, options_.keyboard) != options_.keyboard) {
        static_cast<void>(borrow_keyboard());
        connection().internal().keyboards_changed();
    }
    if (previous == options_) {
        return {};
    }
    if (xdg_popup_get_version(role_.get()) >= XDG_POPUP_REPOSITION_SINCE_VERSION) {
        // The answer is a configure event with the new place.
        xdg_popup_reposition(role_.get(), make_positioner().get(), 0);
        return {};
    }
    hide();
    return show();
}

} // namespace minnow::wayland
