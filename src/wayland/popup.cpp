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
    const auto &[top, right, bottom, left] = options.around;
    if (std::min({top, right, bottom, left}) < 0 ||
        std::max({top, right, bottom, left}) > side_limit / 4) {
        return failure("The room around a popup must be between 0 and " +
                       std::to_string(side_limit / 4));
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
        const auto [width, height] =
            place.empty() ? self.options_.size : Size{place.width, place.height};
        const auto &[top, right, bottom, left] = self.options_.around;
        self.Window::configure({width + left + right, height + top + bottom}, serial);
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
    auto anchor = options_.anchor;
    if (parent_->shell_surface() != nullptr) {
        // It counts from the content of the parent.
        anchor.x -= parent_->around().left;
        anchor.y -= parent_->around().top;
        anchor = inside(anchor, parent_->content_size());
    } else {
        anchor = inside(anchor, parent_->size());
    }
    anchor.x += expected_x_;
    anchor.y += expected_y_;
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
    has_geometry_ = waits_for_parent_ = false;
    expected_x_ = expected_y_ = 0;
}

void Popup::acknowledge(std::uint32_t serial) {
    xdg_surface_ack_configure(shell_surface_.get(), serial);
    send_geometry();
}

void Popup::send_geometry() {
    const auto room = around();
    if (has_geometry_ || room != Margins{}) {
        has_geometry_ = true;
        const auto [width, height] = content_size();
        xdg_surface_set_window_geometry(shell_surface_.get(), room.left, room.top, width, height);
    }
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
    if (std::exchange(previous.keyboard, options_.keyboard) != options_.keyboard && attached_) {
        static_cast<void>(borrow_keyboard());
        connection().internal().keyboards_changed();
    }
    if (role_ == nullptr) {
        return {};
    }
    if (const auto before = std::exchange(previous.around, options_.around);
        before != options_.around) {
        around_changed();
        if (previous.size == options_.size && !size().empty()) {
            resize_around(before);
            send_geometry();
        }
    }
    if (previous == options_) {
        return {};
    }
    if (xdg_popup_get_version(role_.get()) >= XDG_POPUP_REPOSITION_SINCE_VERSION) {
        reposition();
        return {};
    }
    hide();
    return show();
}

// The answer is a configure event with the new place.
void Popup::reposition() {
    xdg_popup_reposition(role_.get(), make_positioner().get(), 0);
}

bool Popup::expect_parent(int x, int y) {
    // The first picture has to come together with the first answer.
    if (role_ == nullptr || !mapped_ ||
        xdg_popup_get_version(role_.get()) < XDG_POPUP_REPOSITION_SINCE_VERSION) {
        return false;
    }
    waits_for_parent_ = true;
    expected_x_ = x;
    expected_y_ = y;
    reposition();
    return true;
}

void Popup::follow_parent(int x, int y) {
    if (!std::exchange(waits_for_parent_, false)) {
        return;
    }
    const bool right = x == expected_x_ && y == expected_y_;
    options_.anchor.x += x;
    options_.anchor.y += y;
    expected_x_ = expected_y_ = 0;
    if (!right) {
        reposition();
    }
    changed();
}

} // namespace minnow::wayland
