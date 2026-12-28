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
        self.Window::configure(
            {side(width, self.options_.size.width), side(height, self.options_.size.height)},
            serial);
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
    lent_ = returning_ = false;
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
        wl_surface_commit(surface());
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

void LayerWindow::send_options(const Options *previous) {
    auto *role = role_.get();
    const auto version = zwlr_layer_surface_v1_get_version(role);
    const auto &now = options_;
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

Result<void> LayerWindow::change(Options options) {
    if (auto valid = check(options); !valid) {
        return valid;
    }
    const auto previous = std::exchange(options_, std::move(options));
    if (visible() && options_ != previous) {
        if (options_.keyboard != previous.keyboard) {
            connection().internal().keyboards_changed();
        }
        send_options(&previous);
        changed();
    }
    return {};
}

} // namespace minnow::wayland
