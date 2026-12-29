#pragma once

#include <cstdint>
#include <filesystem>
#include <map>
#include <memory>
#include <string>
#include <string_view>
#include <sys/types.h>
#include <vector>

struct wl_display;
struct wl_proxy;
struct wl_registry;
struct wl_seat;
struct wp_security_context_manager_v1;
struct xkb_context;
struct xkb_keymap;
struct xkb_state;
struct zwlr_output_head_v1;
struct zwlr_output_manager_v1;
struct zwlr_virtual_pointer_v1;
struct zwp_virtual_keyboard_manager_v1;
struct zwp_virtual_keyboard_v1;

namespace minnow::test {

// What a monitor shows, in real pixels.
struct Screenshot {
    int width = 0, height = 0;
    std::vector<std::uint32_t> pixels; // 0xffRRGGBB
    std::uint32_t at(int x, int y) const;
};

// A real compositor without a screen, in a folder of its own. It never touches
// the session that the tests run in.
class Desktop {
  public:
    // How it draws. All but the last leave the graphics card alone.
    enum class Drawing : std::uint8_t {
        cpu,    // and takes pictures from programs only in shared memory
        shared, // with a software renderer that also takes them as a graphics card would
        card,
    };
    // Null if the compositor is not installed. Monitors are called HEADLESS-1 and
    // so on, are 1280x720, and stand next to each other. niri needs another
    // desktop with one monitor, which it fills. The keyboard goes to the window
    // that was clicked, or to the one under the pointer.
    static std::unique_ptr<Desktop> start(const std::string &compositor, int monitors,
                                          const Desktop *outer = nullptr,
                                          bool focus_follows_mouse = false,
                                          Drawing drawing = Drawing::cpu);
    // Whether this computer has what Drawing::shared needs.
    static bool can_share();
    ~Desktop();
    Desktop(const Desktop &) = delete;
    Desktop &operator=(const Desktop &) = delete;

    // For Connection::connect().
    const char *socket() const noexcept { return socket_.c_str(); }
    const std::filesystem::path &folder() const noexcept { return folder_; }

    // The same for a program in a sandbox, as Flatpak does it.
    std::string sandbox(const std::string &app_id);

    void signal(int number) const;
    // Changes a monitor as a settings program would. Returns once it is done.
    void set_monitor(const std::string &name, bool enabled, double scale = 1,
                     std::int32_t transform = 0);
    // The pointer, in logical pixels of the whole desktop.
    void move_pointer(int x, int y);
    void press(std::uint32_t button, bool pressed);
    void scroll(double distance, int clicks);
    // Plugs in a keyboard with an American and a German layout. The first key does
    // the same.
    void add_keyboard();
    // KEY_ENTER and so on. Shift, Caps Lock and the like work as usual.
    void key(std::uint32_t code, bool pressed);
    void tap(std::uint32_t code);
    // The keys for a text in the American layout.
    void type(std::string_view text);
    void use_layout(std::uint32_t index);

    Screenshot screenshot(const std::string &monitor) const;

  private:
    struct Events;
    Desktop() = default;
    void launch(const std::string &compositor, int monitors, const Desktop *outer, Drawing drawing);
    void connect();
    void sync() const;
    void send_modifiers();

    std::filesystem::path folder_;
    std::string socket_;
    pid_t process_ = -1;
    // Stops the compositor and deletes the folder when the other end of the pipe
    // is closed, so nothing is left behind if a test crashes.
    pid_t guard_ = -1;
    int guard_pipe_ = -1;
    wl_display *display_ = nullptr;
    wl_registry *registry_ = nullptr;
    std::vector<wl_proxy *> objects_; // all but the display
    zwlr_output_manager_v1 *monitors_ = nullptr;
    zwlr_virtual_pointer_v1 *pointer_ = nullptr;
    std::uint32_t monitors_serial_ = 0;
    wl_seat *seat_ = nullptr;
    wp_security_context_manager_v1 *sandboxes_ = nullptr;
    std::vector<int> sandbox_ends_; // each is there until its end is closed
    zwp_virtual_keyboard_manager_v1 *keyboards_ = nullptr;
    zwp_virtual_keyboard_v1 *keyboard_ = nullptr;
    xkb_context *xkb_ = nullptr;
    xkb_keymap *keymap_ = nullptr;
    xkb_state *keys_ = nullptr;
    std::map<std::string, zwlr_output_head_v1 *> heads_;
    int applied_ = 0;
    int width_ = 0, height_ = 0;
};

} // namespace minnow::test
