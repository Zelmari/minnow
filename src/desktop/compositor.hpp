#pragma once

#include "base/error.hpp"
#include "base/loop.hpp"

#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace minnow::wayland {
class Connection;
}

namespace minnow::desktop {

// The connection to a compositor's own socket, which tells what the standard
// protocols cannot: which workspace a window is on, whether it wants attention
// and which sandbox it runs in.
class Compositor {
  public:
    enum class Kind : std::uint8_t { none, seaside, sway, niri, hyprland };

    struct Window {
        // The compositor's own number for the window.
        std::uint64_t key = 0;
        // The same as in ext_foreign_toplevel_list_v1.
        std::string identifier;
        // The key of a workspace. None if it is on none, such as in a scratchpad.
        std::optional<std::uint64_t> workspace;
        bool attention = false;
        std::string sandbox;
        bool operator==(const Window &) const = default;
    };
    struct Workspace {
        std::uint64_t key = 0;
        // The same as in ext_workspace_v1, or empty if it is not fit to show.
        std::string name;
        // The monitor, such as DP-1, if the name alone is not enough.
        std::string monitor;
        bool operator==(const Workspace &) const = default;
    };

    struct Handler {
        // Something in windows() or workspaces() is different. The first call
        // means that both are complete.
        std::function<void()> changed;
        // The connection ended. If it is unusable, as with a version that is too
        // old, connecting again makes no sense. May destroy the compositor.
        std::function<void(bool unusable)> ended;
    };

    // What a compositor's environment says about it.
    struct Address {
        Kind kind = Kind::none;
        std::string path;
        // The process that must be listening there, or 0 to accept any. The
        // variables are inherited, so inside another compositor they can point
        // to the outer one.
        int process = 0;
    };
    using GetVariable = std::function<const char *(const char *name)>;
    // The compositors the variables lead to, the most likely one first.
    static std::vector<Address> addresses(const GetVariable &variable);

    // The compositor of this connection, or none if no address is its own.
    static Address of(const wayland::Connection &connection, const std::vector<Address> &addresses);

    // The first address where that process listens. 0 stands for any process.
    // Connects for a moment to find out.
    static Address choose(Loop &loop, const std::vector<Address> &addresses, int process);

    static Result<std::unique_ptr<Compositor>> connect(Loop &loop, const Address &address,
                                                       Handler handler);

    Compositor(const Compositor &) = delete;
    Compositor &operator=(const Compositor &) = delete;
    virtual ~Compositor() = default;

    const std::vector<Window> &windows() const noexcept { return windows_; }
    const std::vector<Workspace> &workspaces() const noexcept { return workspaces_; }

    // Asks to move a window without following it, as far as the compositor can
    // do that. The window is a key. The name and the monitor are those of the
    // workspace in ext_workspace_v1. False if the compositor's socket has not
    // mentioned that workspace, which can be news that is still on its way.
    virtual bool move(std::uint64_t window, const std::string &workspace,
                      const std::string &monitor) = 0;
    // A window became visible or hidden. For compositors that do not report every
    // move.
    virtual void window_shown() {}

  protected:
    explicit Compositor(Handler handler) noexcept : handler_(std::move(handler)) {}

    // These return whether something is different now.
    bool put(Window window);
    bool drop(std::uint64_t window);
    bool set_attention(std::uint64_t window, bool attention);
    static std::string workspace_name(std::string_view name);

    Handler handler_;
    std::vector<Window> windows_;
    std::vector<Workspace> workspaces_;
};

} // namespace minnow::desktop
