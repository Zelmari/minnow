#pragma once

#include "base/error.hpp"
#include "base/fd.hpp"
#include "base/loop.hpp"
#include "base/signal.hpp"
#include "wayland/monitor.hpp"

#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <vector>

struct wl_callback;
struct wl_compositor;
struct wl_display;
struct wl_interface;
struct wl_proxy;
struct wl_registry;
struct wl_shm;

// The connection to the compositor: what it offers, which monitors there are,
// and the traffic. Windows are in window.hpp.
//
// It never waits. Requests are sent right before the loop sleeps, and answers
// arrive as callbacks. When nothing changes on either side, nothing runs.
namespace minnow::wayland {

class Seat;
class Window;

// Protocols that a compositor may lack. Everything that depends on one is
// written to work without it or to fail with a clear message.
enum class Protocol : std::uint8_t {
    activation,        // xdg_activation_v1: open programs with the focus
    background_effect, // ext_background_effect_v1: blur behind windows
    clipboard,         // ext_data_control_v1, or zwlr_data_control_v1 before that
    cursor_shape,      // wp_cursor_shape_v1
    decoration,        // zxdg_decoration_v1: title bars drawn by the compositor
    fractional_scale,  // wp_fractional_scale_v1
    idle_inhibit,      // zwp_idle_inhibit_unstable_v1: keep the computer awake
    idle_notify,       // ext_idle_notify_v1
    image_capture,     // ext_image_copy_capture_v1: pictures of windows
    layer_shell,       // zwlr_layer_shell_v1: bars and panels
    output_power,      // zwlr_output_power_management_v1: turn monitors off
    session_lock,      // ext_session_lock_v1
    single_pixel,      // wp_single_pixel_buffer_v1
    text_input,        // zwp_text_input_v3: input methods
    viewporter,        // wp_viewporter
    window_source,     // ext_foreign_toplevel_image_capture_source_v1: which window
    xdg_output,        // zxdg_output_v1: logical position of monitors
    xdg_shell,         // xdg_wm_base: popups and normal windows
};
inline constexpr std::size_t protocol_count = 18;

// Destroys any protocol object. The compositor hears of it if the protocol has a
// "destroy" or "release" request for it.
void destroy_object(void *object) noexcept;
struct Destroy {
    template <typename T> void operator()(T *object) const noexcept { destroy_object(object); }
};
template <typename T> using Owned = std::unique_ptr<T, Destroy>;

class Connection {
  public:
    // Something the compositor offers, from the registry.
    struct Global {
        std::uint32_t name;
        std::uint32_t version;
        std::string interface;
    };

    // Connects to a socket such as "wayland-1", or to the session's own one.
    // The connection is not ready() yet. Add listeners before the loop runs.
    static Result<std::unique_ptr<Connection>> connect(Loop &loop, const char *socket = nullptr);
    static Result<std::unique_ptr<Connection>> connect(Loop &loop, Fd socket);
    // The socket of a new connection that nobody has used yet, for the above.
    static Result<Fd> open_socket();
    // Destroy everything that uses the connection first. Not allowed inside a
    // callback from this part, other than on_lost.
    ~Connection();
    Connection(const Connection &) = delete;
    Connection &operator=(const Connection &) = delete;

    // The compositor has told us about everything it offers and all monitors.
    bool ready() const noexcept { return ready_; }
    Signal<> on_ready;
    // The compositor is gone, or has thrown us out. All windows are gone too,
    // without a call to closed(). This happens once.
    Signal<const Error &> on_lost;
    // Something is wrong but Minnow goes on, for example with a broken keymap.
    Signal<const Error &> on_problem;
    // For parts that build on this one. on_problem runs later, from the loop.
    void report(Error problem);

    // Whether something can be used. This may change while running.
    bool supports(Protocol protocol) const noexcept;
    // Whether the compositor blurs behind windows at the moment.
    bool can_blur() const noexcept { return can_blur_; }
    Signal<> on_support_changed;

    // For protocols that this part does not know. Look things up by the name of
    // the interface; version is 0 if the compositor does not have it.
    std::span<const Global> globals() const noexcept { return globals_; }
    std::uint32_t version(std::string_view interface) const noexcept;
    // Binds the newest version that both sides know, up to the given one, or
    // returns null if the compositor does not offer it. The caller owns it.
    //     Owned<ext_workspace_manager_v1> manager(
    //         connection.bind<ext_workspace_manager_v1>(ext_workspace_manager_v1_interface, 1));
    template <typename T> T *bind(const wl_interface &interface, std::uint32_t newest) {
        return static_cast<T *>(bind_global(interface, newest));
    }
    // These also run for what exists at the start, before on_ready.
    Signal<const Global &> on_global_added;
    Signal<const Global &> on_global_removed;

    std::span<const std::unique_ptr<Monitor>> monitors() const noexcept { return monitors_; }
    const Monitor *monitor(std::string_view name) const noexcept;
    const Monitor *monitor(const wl_output *output) const noexcept;
    // Added also runs once for each monitor that is there at the start, before
    // on_ready, so listening is enough to open a window on all of them. Removed
    // runs after windows on the monitor got closed(), and is the last chance to
    // use it.
    Signal<const Monitor &> on_monitor_added;
    Signal<const Monitor &> on_monitor_changed;
    Signal<const Monitor &> on_monitor_removed;

    bool has_keyboard() const noexcept;
    Signal<> on_keyboard_changed;

    Loop &loop() const noexcept { return loop_; }
    // Null after on_lost.
    wl_display *display() const noexcept { return lost_ ? nullptr : display_; }
    // Runs when the compositor has handled every request made so far. Never
    // runs if the connection is lost first.
    void after_sync(std::function<void()> callback);

    struct Internal;
    Internal &internal() noexcept { return *internal_; }

  private:
    Connection(Loop &loop, wl_display *display);
    static Result<std::unique_ptr<Connection>> start(Loop &loop, wl_display *display);
    void *bind_global(const wl_interface &interface, std::uint32_t newest);

    friend Internal;
    Loop &loop_;
    wl_display *display_;
    bool ready_ = false;
    bool lost_ = false;
    bool can_blur_ = false;
    std::vector<Global> globals_;
    std::vector<std::unique_ptr<Monitor>> monitors_;
    std::unique_ptr<Internal> internal_;
};

} // namespace minnow::wayland
