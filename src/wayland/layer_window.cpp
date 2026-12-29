#include "base/limits.hpp"
#include "wayland/internal.hpp"

namespace minnow::wayland {
namespace {

bool fits(int side) noexcept {
    return side >= -side_limit && side <= side_limit;
}

// The compositor would end the connection over any of these.
Result<void> check(const LayerWindow::Options &options) {
    const auto &[top, bottom, left, right] = options.anchors;
    const auto [width, height] = options.size;
    if (width < 0 || height < 0 || width > side_limit || height > side_limit) {
        return failure("The size of a panel must be between 0 and " + std::to_string(side_limit));
    }
    if (width == 0 && !(left && right)) {
        return failure("A panel needs a width, unless it is anchored to the left and right");
    }
    if (height == 0 && !(top && bottom)) {
        return failure("A panel needs a height, unless it is anchored to the top and bottom");
    }
    const auto fits_around = [](int side) { return side >= 0 && side <= side_limit / 4; };
    const auto &around = options.around;
    if (!fits_around(around.top) || !fits_around(around.right) || !fits_around(around.bottom) ||
        !fits_around(around.left)) {
        return failure("The room around a panel must be between 0 and " +
                       std::to_string(side_limit / 4));
    }
    const auto &margins = options.margins;
    if (!fits(margins.top) || !fits(margins.right) || !fits(margins.bottom) ||
        !fits(margins.left) || options.reserve < -1 || options.reserve > side_limit) {
        return failure("The margins or reserved space of a panel are too large");
    }
    return {};
}

} // namespace

struct LayerWindow::Events {
    static void configure(LayerWindow &self, std::uint32_t serial, std::uint32_t width,
                          std::uint32_t height) {
        // 0 leaves the choice to us.
        const auto side = [](std::uint32_t given, int wanted) {
            return given == 0 ? wanted
                              : static_cast<int>(std::min(given, std::uint32_t{side_limit}));
        };
        const auto wanted = self.sent_options().size;
        self.Window::configure({side(width, wanted.width), side(height, wanted.height)}, serial);
    }
    static void closed(LayerWindow &self) { self.close(); }

    static constexpr zwlr_layer_surface_v1_listener layer{
        .configure = Callback<configure>::call,
        .closed = Callback<closed>::call,
    };
};

LayerWindow::LayerWindow(Connection &connection, WindowOwner &owner, Options options)
    : Window(connection, owner), options_(std::move(options)) {}

LayerWindow::~LayerWindow() {
    hide();
}

Result<void> LayerWindow::create_role() {
    if (auto valid = check(options_); !valid) {
        return valid;
    }
    auto &internal = connection().internal();
    auto *shell = internal.manager<zwlr_layer_shell_v1>();
    if (shell == nullptr) {
        return internal.missing("A bar or panel", Protocol::layer_shell);
    }
    wl_output *output = nullptr;
    if (!options_.monitor.empty()) {
        const auto *monitor = connection().monitor(options_.monitor);
        if (monitor == nullptr) {
            return failure("There is no monitor called " + options_.monitor);
        }
        output = monitor->output;
        stay_on(*monitor);
    }
    role_.reset(zwlr_layer_shell_v1_get_layer_surface(shell, surface(), output,
                                                      static_cast<std::uint32_t>(options_.layer),
                                                      cut(options_.name, limits::name).c_str()));
    zwlr_layer_surface_v1_add_listener(role_.get(), &Events::layer, this);
    send_options(nullptr);
    return {};
}

void LayerWindow::destroy_role() noexcept {
    appeared_ = lent_ = returning_ = false;
    role_.reset();
}

void LayerWindow::acknowledge(std::uint32_t serial) {
    zwlr_layer_surface_v1_ack_configure(role_.get(), serial);
}

bool LayerWindow::wants_keyboard() const noexcept {
    return options_.keyboard != KeyboardMode::none;
}

void LayerWindow::send_keyboard() {
    auto mode = lent_ ? KeyboardMode::exclusive : options_.keyboard;
    // Older compositors would let it take the keyboard from everything else.
    if (mode == KeyboardMode::on_demand &&
        zwlr_layer_surface_v1_get_version(role_.get()) <
            ZWLR_LAYER_SURFACE_V1_KEYBOARD_INTERACTIVITY_ON_DEMAND_SINCE_VERSION) {
        mode = KeyboardMode::none;
    }
    // niri gives the keyboard to a window that wants it on demand as soon as it
    // appears, even without a click.
    if (mode == KeyboardMode::on_demand && !appeared_) {
        mode = KeyboardMode::none;
    }
    zwlr_layer_surface_v1_set_keyboard_interactivity(role_.get(), static_cast<std::uint32_t>(mode));
}

bool LayerWindow::lend_keyboard() {
    // If the keyboard is here to stay, asking could only lose it afterwards.
    if (role_ == nullptr || options_.keyboard == KeyboardMode::exclusive ||
        (!returning_ && connection().internal().has_keyboard(*this))) {
        return false;
    }
    returning_ = false;
    if (!std::exchange(lent_, true)) {
        send_keyboard(); // exclusive, because on_demand would need another click
        changed();
        send_changes();
    }
    return true;
}

void LayerWindow::take_keyboard_back() {
    if (!lent_ && !returning_) {
        return;
    }
    const bool here = connection().internal().has_keyboard(*this);
    returning_ = returning_ && here;
    if (lent_ && !popups_need_keyboard()) {
        lent_ = false;
        returning_ = here; // until the compositor has heard of it
        send_keyboard();
        changed();
    }
}

void LayerWindow::appeared() {
    appeared_ = true;
    if (!lent_ && options_.keyboard == KeyboardMode::on_demand) {
        send_keyboard();
        changed();
    }
}

Margins LayerWindow::around() const noexcept {
    return room_around(options_);
}

Margins LayerWindow::room_around(const Options &options) noexcept {
    const auto &[top, bottom, left, right] = options.anchors;
    const auto &margins = options.margins;
    auto result = options.around;
    const auto limit = [](int &near, int &far, bool at_near, bool at_far, int size, int near_margin,
                          int far_margin) {
        if (at_near == at_far && size != 0) {
            near = far = std::max(near, far); // or it would not be in the middle
            return;
        }
        // Beyond the edge is nothing, or another monitor.
        near = at_near ? std::clamp(near_margin, 0, near) : near;
        far = at_far ? std::clamp(far_margin, 0, far) : far;
    };
    limit(result.left, result.right, left, right, options.size.width, margins.left, margins.right);
    limit(result.top, result.bottom, top, bottom, options.size.height, margins.top, margins.bottom);
    return result;
}

LayerWindow::Options LayerWindow::sent_options() const noexcept {
    const auto room = around();
    auto result = options_;
    auto &[width, height] = result.size;
    width += width != 0 ? room.left + room.right : 0;
    height += height != 0 ? room.top + room.bottom : 0;
    result.margins = {.top = result.margins.top - room.top,
                      .right = result.margins.right - room.right,
                      .bottom = result.margins.bottom - room.bottom,
                      .left = result.margins.left - room.left};
    // The compositor adds the margin at the edge, which is smaller now.
    const auto &[top, bottom, left, right] = result.anchors;
    if (result.reserve > 0 && top != bottom && left == right) {
        result.reserve += top ? room.top : room.bottom;
    } else if (result.reserve > 0 && left != right && top == bottom) {
        result.reserve += left ? room.left : room.right;
    }
    return result;
}

void LayerWindow::send_options(const Options *previous) {
    auto *role = role_.get();
    const auto version = zwlr_layer_surface_v1_get_version(role);
    const auto now = sent_options();
    if (previous == nullptr || now.size != previous->size) {
        zwlr_layer_surface_v1_set_size(role, static_cast<std::uint32_t>(now.size.width),
                                       static_cast<std::uint32_t>(now.size.height));
    }
    if (previous == nullptr || now.anchors != previous->anchors) {
        const auto edge = [](bool set, std::uint32_t bit) { return set ? bit : 0; };
        zwlr_layer_surface_v1_set_anchor(
            role, edge(now.anchors.top, ZWLR_LAYER_SURFACE_V1_ANCHOR_TOP) |
                      edge(now.anchors.bottom, ZWLR_LAYER_SURFACE_V1_ANCHOR_BOTTOM) |
                      edge(now.anchors.left, ZWLR_LAYER_SURFACE_V1_ANCHOR_LEFT) |
                      edge(now.anchors.right, ZWLR_LAYER_SURFACE_V1_ANCHOR_RIGHT));
    }
    if (previous == nullptr || now.margins != previous->margins) {
        const auto &[top, right, bottom, left] = now.margins;
        zwlr_layer_surface_v1_set_margin(role, top, right, bottom, left);
    }
    if (previous == nullptr || now.reserve != previous->reserve) {
        zwlr_layer_surface_v1_set_exclusive_zone(role, now.reserve);
    }
    if (previous == nullptr || now.keyboard != previous->keyboard) {
        send_keyboard();
    }
    if (previous != nullptr && now.layer != previous->layer &&
        version >= ZWLR_LAYER_SURFACE_V1_SET_LAYER_SINCE_VERSION) {
        zwlr_layer_surface_v1_set_layer(role, static_cast<std::uint32_t>(now.layer));
    }
}

bool LayerWindow::move_popups_first(const Options &options) {
    const auto room = room_around(options), before = around();
    const int x = room.left - before.left, y = room.top - before.top;
    if (x == 0 && y == 0) {
        if (std::exchange(popups_asked_, false)) {
            for (auto *popup : popups()) {
                popup->follow_parent(0, 0);
            }
        }
        return false;
    }
    if (popups_asked_ || !visible() || !check(options)) {
        return false;
    }
    for (auto *popup : popups()) {
        popups_asked_ = popup->expect_parent(x, y) || popups_asked_;
    }
    return popups_asked_;
}

Result<void> LayerWindow::change(Options options) {
    if (auto valid = check(options); !valid) {
        return valid;
    }
    popups_asked_ = false;
    const auto room = around();
    const auto sent = sent_options();
    const auto previous = std::exchange(options_, std::move(options));
    if (visible() && options_ != previous) {
        if (around() != room) {
            around_changed();
            if (options_.size == previous.size && options_.anchors == previous.anchors) {
                resize_around(room);
            }
        }
        if (options_.keyboard != previous.keyboard) {
            connection().internal().keyboards_changed();
        }
        send_options(&sent);
        changed();
    }
    return {};
}

} // namespace minnow::wayland
