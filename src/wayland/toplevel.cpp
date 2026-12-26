#include "base/limits.hpp"
#include "wayland/internal.hpp"

#include <algorithm>

namespace minnow::wayland {
namespace {

Result<void> check(const Toplevel::Options &options) {
    const auto wrong = [](Size size) {
        return size.width < 0 || size.height < 0 || size.width > side_limit ||
               size.height > side_limit;
    };
    const auto &[title, app_id, size, smallest, largest] = options;
    if (size.empty() || wrong(size) || wrong(smallest) || wrong(largest)) {
        return failure("The size of a window must be between 1 and " + std::to_string(side_limit));
    }
    if ((largest.width != 0 && largest.width < smallest.width) ||
        (largest.height != 0 && largest.height < smallest.height)) {
        return failure("The largest size of a window is below its smallest size");
    }
    return {};
}

} // namespace

struct Toplevel::Events {
    static void state(Toplevel &self, std::int32_t width, std::int32_t height, wl_array *states) {
        self.wanted_ = {width, height};
        self.active_ = self.fullscreen_ = false;
        const std::span values(static_cast<const std::uint32_t *>(states->data),
                               states->size / sizeof(std::uint32_t));
        for (const auto value : values) {
            self.active_ |= value == XDG_TOPLEVEL_STATE_ACTIVATED;
            self.fullscreen_ |= value == XDG_TOPLEVEL_STATE_FULLSCREEN;
        }
    }
    static void close(Toplevel &self) { self.owner().close_requested(); }
    static void configure(Toplevel &self, std::uint32_t serial) {
        // 0 leaves the choice to us.
        const auto current = self.size().empty() ? self.options_.size : self.size();
        self.Window::configure({self.wanted_.width > 0 ? self.wanted_.width : current.width,
                                self.wanted_.height > 0 ? self.wanted_.height : current.height},
                               serial);
    }

    static constexpr xdg_toplevel_listener toplevel{
        .configure = Callback<state>::call,
        .close = Callback<close>::call,
        .configure_bounds = ignore,
        .wm_capabilities = ignore,
    };
    static constexpr xdg_surface_listener surface{.configure = Callback<configure>::call};
};

Toplevel::Toplevel(Connection &connection, WindowOwner &owner, Options options)
    : Window(connection, owner), options_(std::move(options)) {}

Toplevel::~Toplevel() {
    hide();
}

Result<void> Toplevel::create_role() {
    if (auto valid = check(options_); !valid) {
        return valid;
    }
    auto &internal = connection().internal();
    auto *shell = internal.manager<xdg_wm_base>();
    if (shell == nullptr) {
        return internal.missing("A window", Protocol::xdg_shell);
    }
    shell_surface_.reset(xdg_wm_base_get_xdg_surface(shell, surface()));
    xdg_surface_add_listener(shell_surface_.get(), &Events::surface, this);
    role_.reset(xdg_surface_get_toplevel(shell_surface_.get()));
    xdg_toplevel_add_listener(role_.get(), &Events::toplevel, this);
    if (auto *decorations = internal.manager<zxdg_decoration_manager_v1>()) {
        decoration_.reset(
            zxdg_decoration_manager_v1_get_toplevel_decoration(decorations, role_.get()));
        zxdg_toplevel_decoration_v1_set_mode(decoration_.get(),
                                             ZXDG_TOPLEVEL_DECORATION_V1_MODE_SERVER_SIDE);
    }
    send_options();
    return {};
}

void Toplevel::send_options() {
    auto *role = role_.get();
    xdg_toplevel_set_title(role, cut(options_.title, limits::window_title).c_str());
    xdg_toplevel_set_app_id(role, cut(options_.app_id, limits::app_id).c_str());
    xdg_toplevel_set_min_size(role, options_.smallest.width, options_.smallest.height);
    xdg_toplevel_set_max_size(role, options_.largest.width, options_.largest.height);
}

void Toplevel::destroy_role() noexcept {
    decoration_.reset();
    role_.reset();
    shell_surface_.reset();
    wanted_ = {};
    active_ = fullscreen_ = false;
}

void Toplevel::acknowledge(std::uint32_t serial) {
    xdg_surface_ack_configure(shell_surface_.get(), serial);
}

Result<void> Toplevel::change(Options options) {
    if (auto valid = check(options); !valid) {
        return valid;
    }
    if (std::exchange(options_, options) != options && visible()) {
        send_options();
        changed();
    }
    return {};
}

} // namespace minnow::wayland
