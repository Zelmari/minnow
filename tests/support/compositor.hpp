#pragma once

#include "base/fd.hpp"
#include "base/loop.hpp"
#include "wayland/geometry.hpp"

#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>
#include <wayland-server.h>

// A compositor without a screen, inside the test program and on the same loop.
// It does exactly what a test tells it to, and it is as strict as real ones:
// mistakes end the connection, and things that would look wrong on a screen are
// collected in faults.
namespace minnow::test {

using wayland::Area;
using wayland::Size;

class Compositor;

struct Output {
    Compositor &compositor;
    std::string name;
    int x = 0, y = 0;
    Size mode{1920, 1080}; // real pixels, before turning
    std::uint32_t scale = 120;
    int transform = 0;
    wl_global *global = nullptr;
    std::vector<wl_resource *> resources{}, details{};

    Size logical() const;
    void describe(wl_resource *resource) const;
    void describe_details(wl_resource *resource) const;
    // Tells clients after a change.
    void send() const;
};

struct Positioner {
    Size size;
    Area anchor_rect;
    std::uint32_t anchor = 0, gravity = 0, adjustment = 0;
    int offset_x = 0, offset_y = 0;
    bool reactive = false;
    Area place() const;
};

struct Layer {
    std::string name;
    std::uint32_t layer = 0, anchors = 0, keyboard = 0;
    Size size;
    int top = 0, right = 0, bottom = 0, left = 0;
    int zone = 0;
    bool operator==(const Layer &) const = default;
};

struct Surface {
    enum class Role : std::uint8_t { none, layer, popup, toplevel, lock };

    Compositor &compositor;
    wl_resource *resource;
    Role role = Role::none;
    int buffer_scale = 1;
    wl_resource *role_resource = nullptr, *shell_resource = nullptr;
    wl_resource *viewport = nullptr, *fractional = nullptr, *effect = nullptr;

    // What takes effect with the next commit.
    struct Pending {
        bool attached = false;
        wl_resource *buffer = nullptr;
        std::vector<Area> damage;
        std::vector<wl_resource *> frames;
        std::optional<std::optional<std::vector<Area>>> input;
        std::optional<std::vector<Area>> opaque, blur;
        std::optional<Size> destination;
        int buffer_scale = 1;
        Layer layer;
    } pending;

    // What is on the screen.
    bool mapped = false;
    Size pixels;                        // of the buffer
    std::vector<std::uint32_t> content; // built up from damage only
    std::vector<Area> damage;           // of the last frame
    Size destination;                   // 0 without a viewport
    std::vector<wl_resource *> frames;
    std::optional<std::vector<Area>> input;
    std::vector<Area> opaque, blur;
    wl_resource *buffer = nullptr; // still in use

    std::function<void()> on_commit; // after each one
    int commits = 0, painted = 0;    // all commits, and those with a buffer

    // Role state.
    Layer layer;
    std::uint32_t keyboard_when_mapped = 0; // what layer.keyboard was then
    Output *output = nullptr;
    Positioner positioner;
    Surface *parent = nullptr;
    std::vector<Surface *> popups;
    std::optional<std::uint32_t> grab; // the serial
    std::optional<Area> geometry;      // the part that counts for its place
    std::string title, app_id;
    bool server_decoration = false;
    bool asked = false; // has committed without a buffer
    bool acknowledged = false;
    std::vector<std::uint32_t> configures; // sent and not yet acknowledged
    Size configured, acknowledged_size;
    std::map<std::uint32_t, Size> sizes; // for each serial
    std::map<std::uint32_t, Area> places;
    Area acknowledged_place, place; // of a popup; the second is on the screen
    int acknowledgements = 0;

    // The logical size on the screen.
    Size size() const;
    std::uint32_t pixel(int x, int y) const;
    void configure(Size size);
    void close(); // layer: closed, popup: done, toplevel: asks
    void set_scale(std::uint32_t scale);
    void finish_frame();
    void commit();
    void acknowledge(std::uint32_t serial);
};

struct Seat {
    Compositor &compositor;
    std::uint32_t capabilities = 0;
    wl_global *global = nullptr;
    std::vector<wl_resource *> resources{}, pointers{}, keyboards{}, touches{}, text_inputs{},
        shapes{};
    std::string keymap{};
    int repeat_rate = 25, repeat_delay = 600;

    // What the client has done.
    std::uint32_t shape = 0;
    std::uint32_t shape_serial = 0;
    Surface *cursor = nullptr;
    int cursor_x = 0, cursor_y = 0;
    bool cursor_hidden = false;
    struct Text {
        bool enabled = false;
        std::string surrounding{};
        int cursor = 0, anchor = 0;
        std::uint32_t cause = 0, hint = 0, purpose = 0;
        Area area{};
        std::uint32_t commits = 0;
    } text;
    std::vector<std::string> text_requests;

    void set_capabilities(std::uint32_t capabilities);
    std::uint32_t enter(Surface &surface, double x, double y);
    void leave(Surface &surface);
    void motion(double x, double y);
    std::uint32_t button(std::uint32_t button, bool pressed);
    void frame();
    void focus(Surface &surface);
    void unfocus(Surface &surface);
    std::uint32_t key(std::uint32_t key, bool pressed);
    void modifiers(std::uint32_t held, std::uint32_t locked = 0, std::uint32_t layout = 0);
    void text_enter(Surface &surface);
    void text_leave(Surface &surface);
    void text_done(std::uint32_t serial);
};

struct Idle {
    wl_resource *resource;
    std::uint32_t timeout;
    bool input_only;
};

// Somebody who can turn a monitor off.
struct Power {
    wl_resource *resource;
    std::string output;
};

struct Lock {
    wl_resource *resource = nullptr;
    bool locked = false, unlocked = false, taken_back = false;
};

// A window of another program, filled with one color, that clients can capture.
struct Program {
    std::string identifier;
    Size size;
    std::uint32_t color = 0;
    std::uint32_t format = 0x34325241;
    enum class Fault : std::uint8_t { none, unknown, wrong_buffer, silent, stopped };
    Fault fault = Fault::none;
    bool always = false;                       // the fault stays
    std::vector<std::uint32_t> shm_formats{0}; // ARGB8888
    std::optional<std::uint32_t> right{};      // color of the right half
    std::uint32_t transform = 0;               // as in wl_output
    int asked = 0;                             // requests for a picture so far
    int captures = 0;                          // and those that got one
};

class Compositor {
  public:
    struct Options {
        // Interfaces that are not offered.
        std::vector<std::string> without{};
        // Interfaces offered in an older version.
        std::map<std::string, int, std::less<>> versions{};
        bool output = true;
        bool seat = true;
    };
    // When a client gets its buffers back. Drivers copy the pixels at once,
    // software drawing needs them until the next frame.
    enum class Release : std::uint8_t { at_once, when_replaced, never };

    explicit Compositor(Loop &loop);
    Compositor(Loop &loop, Options options);
    ~Compositor();
    Compositor(const Compositor &) = delete;
    Compositor &operator=(const Compositor &) = delete;

    // The client's end of a new connection.
    Fd connect();
    // Takes the compositor's end of a connection, from a socket.
    void accept(Fd client);
    // Ends all connections, as after a request that is not allowed.
    void throw_out();
    // Stops reading and writing, as if it hangs.
    void freeze(bool frozen);
    // Reads what clients have sent so far and answers, while nothing else runs.
    void read_requests();
    // Ends as if it crashed.
    void die();
    std::uint32_t serial() { return wl_display_next_serial(display_); }

    Output &add_output(Output output);
    // Like unplugging it. Windows on it are closed before or after clients hear
    // about the monitor.
    void remove_output(Output &output, bool close_first = true);
    Seat &add_seat(std::uint32_t capabilities);
    void remove_seat(Seat &seat);
    // Adds or removes a global of a protocol while running.
    void withdraw(std::string_view interface);
    void announce(std::string_view interface);

    // The only surface with a role, or the one at this place.
    Surface *window(std::size_t index = 0) const;
    std::size_t window_count() const;

    // Clients can only list and capture programs once there was one.
    Program &add_program(Program program);
    // Shows something else in it.
    void change_program(Program &program, std::uint32_t color, Size size);
    void remove_program(Program &program);
    // How many lists of programs and how many captures clients have now.
    std::size_t program_lists() const noexcept { return program_lists_.size(); }
    std::size_t running_captures() const noexcept { return captures_.size(); }

    void set_blur(bool enabled);
    void finish_frames();

    // Data that another program offers on the clipboard.
    void offer(std::map<std::string, std::string> data);
    // Ends the clipboard as compositors do when its seat goes.
    void finish_clipboard();
    std::size_t clipboard_devices() const noexcept { return data_devices_.size(); }
    // Asks the client that owns the clipboard for its data.
    Fd paste(const std::string &type);

    Release release = Release::when_replaced;
    // What a client has sent together is done, so the monitor could show it.
    std::function<void()> on_frame;
    // Frames end at once, or only with finish_frames().
    bool hold_frames = false;
    // Pictures in graphics memory. Here, that is any file with rows of pixels.
    struct {
        std::uint64_t device = 0;
        std::vector<std::uint64_t> modifiers{0}; // that are accepted
        std::uint32_t missing = 0;               // bytes that the list of formats should have
        bool refuse = false;
        bool stall = false; // do not answer
        int accepted = 0;
        int alive = 0;
    } dmabufs;
    // Whether a lock is granted.
    bool allow_lock = true;
    // Do not answer requests for clipboard data.
    bool stall_clipboard = false;
    std::vector<Fd> stalled; // where the data should go
    std::vector<std::string> faults;

    std::vector<std::unique_ptr<Output>> outputs;
    std::vector<std::unique_ptr<Seat>> seats;
    std::vector<std::unique_ptr<Surface>> surfaces;
    std::vector<std::unique_ptr<Idle>> idles;
    std::vector<Surface *> inhibitors; // windows that keep the computer awake, once mapped
    std::vector<std::unique_ptr<Power>> powers;
    std::map<std::string, bool> asleep; // each monitor that was told
    int power_requests = 0;
    std::vector<std::unique_ptr<Program>> programs;
    std::vector<std::string> activations; // tokens used
    std::vector<std::string> token_requests;
    std::string token = "token-1";
    Lock lock;
    int buffers = 0; // of a single pixel, made so far
    int pongs = 0;
    wl_resource *shell = nullptr; // the last bound xdg_wm_base
    wl_resource *data_source = nullptr;
    std::map<std::string, std::string> clipboard;
    std::vector<std::string> source_types; // what the client offers

  private:
    struct Binder;
    struct Held;
    struct Capture;
    struct ProgramObject;
    friend struct Surface;
    void offer_selection();
    Output *first_output() const;
    void surface_destroyed(Surface &surface);
    void hold_buffer(wl_resource *buffer, std::vector<std::uint32_t> copy);
    void release_buffer(wl_resource *buffer);

    Loop &loop_;
    Options options_;
    wl_display *display_;
    std::map<std::string, wl_global *, std::less<>> globals_;
    std::vector<wl_resource *> effects_, data_devices_;
    std::vector<std::unique_ptr<Held>> held_;
    std::vector<std::unique_ptr<Capture>> captures_;
    std::vector<std::unique_ptr<ProgramObject>> program_objects_;
    std::vector<wl_resource *> program_lists_;
    std::vector<std::unique_ptr<Output>> removed_outputs_;
    std::vector<std::unique_ptr<Seat>> removed_seats_;
    bool dying_ = false; // objects vanish in no particular order
    bool blur_ = true;
    Loop::Watch watch_;
    Loop::Hook hook_;
};

} // namespace minnow::test
