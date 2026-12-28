#include "desktop/compositor.hpp"

#include "base/limits.hpp"
#include "base/utf8.hpp"
#include "desktop/adapters.hpp"
#include "wayland/connection.hpp"

#include <algorithm>
#include <sys/socket.h>
#include <unistd.h>
#include <wayland-client-core.h>

namespace minnow::desktop {

std::vector<Compositor::Address> Compositor::addresses(const GetVariable &variable) {
    const auto get = [&](const char *name) {
        const auto *value = variable(name);
        return std::string(value ? value : "");
    };
    std::vector<Address> result;
    const auto runtime = get("XDG_RUNTIME_DIR");
    if (const auto path = get("SEASIDE_SOCKET"); !path.empty()) {
        result.push_back({Kind::seaside, path});
    } else if (auto display = get("WAYLAND_DISPLAY"); !display.empty() && !runtime.empty()) {
        // Programs that Seaside did not start itself do not get the variable.
        display.erase(0, display.rfind('/') + 1);
        const auto standard = runtime + "/seaside/" + display + ".sock";
        if (access(standard.c_str(), F_OK) == 0) {
            result.push_back({Kind::seaside, standard});
        }
    }
    if (const auto path = get("SWAYSOCK"); !path.empty()) {
        result.push_back({Kind::sway, path});
    }
    if (const auto path = get("NIRI_SOCKET"); !path.empty()) {
        result.push_back({Kind::niri, path});
    }
    if (const auto instance = get("HYPRLAND_INSTANCE_SIGNATURE");
        !instance.empty() && !runtime.empty()) {
        result.push_back({Kind::hyprland, runtime + "/hypr/" + instance});
    }
    return result;
}

// The variables are inherited, so a compositor that runs inside another one can
// have those of both. The right socket belongs to the process that also has the
// Wayland socket.
Compositor::Address Compositor::of(const wayland::Connection &connection,
                                   const std::vector<Address> &addresses) {
    if (connection.display() == nullptr) {
        return {};
    }
    ucred credentials{};
    socklen_t size = sizeof(credentials);
    if (getsockopt(wl_display_get_fd(connection.display()), SOL_SOCKET, SO_PEERCRED, &credentials,
                   &size) != 0) {
        credentials.pid = 0;
    }
    return choose(connection.loop(), addresses, credentials.pid);
}

Compositor::Address Compositor::choose(Loop &loop, const std::vector<Address> &addresses,
                                       int process) {
    for (auto address : addresses) {
        address.process = process;
        if (connect_channel(loop, address, Channel::Framing::lines, {})) {
            return address;
        }
    }
    return {};
}

Result<std::unique_ptr<Compositor>> Compositor::connect(Loop &loop, const Address &address,
                                                        Handler handler) {
    switch (address.kind) {
    case Kind::seaside:
        return connect_seaside(loop, address, std::move(handler));
    case Kind::sway:
        return connect_sway(loop, address, std::move(handler));
    case Kind::niri:
        return connect_niri(loop, address, std::move(handler));
    case Kind::hyprland:
        return connect_hyprland(loop, address, std::move(handler));
    case Kind::none:
        break;
    }
    return failure("This compositor has no socket that Minnow knows");
}

bool Compositor::put(Window window) {
    const auto place = std::ranges::find(windows_, window.key, &Window::key);
    if (place == windows_.end()) {
        windows_.push_back(std::move(window));
        return true;
    }
    if (*place == window) {
        return false;
    }
    *place = std::move(window);
    return true;
}

bool Compositor::drop(std::uint64_t window) {
    return std::erase_if(windows_, [&](const Window &other) { return other.key == window; }) != 0;
}

bool Compositor::set_attention(std::uint64_t window, bool attention) {
    const auto place = std::ranges::find(windows_, window, &Window::key);
    return place != windows_.end() && std::exchange(place->attention, attention) != attention;
}

// A name that has to be cleaned up could be taken for another one.
std::string Compositor::workspace_name(std::string_view name) {
    auto clean = clean_line(name, limits::name);
    return clean == name ? clean : std::string();
}

Result<std::unique_ptr<Channel>> connect_channel(Loop &loop, const Compositor::Address &address,
                                                 Channel::Framing framing, Channel::Handler handler,
                                                 const char *file) {
    const auto path =
        address.kind == Compositor::Kind::hyprland ? address.path + file : address.path;
    auto channel = Channel::connect(loop, path, framing, std::move(handler));
    if (channel && address.process != 0 && (*channel)->peer() != address.process) {
        return failure(path + " belongs to another compositor");
    }
    return channel;
}

} // namespace minnow::desktop
