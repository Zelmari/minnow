#include "support/desktop.hpp"

#include "security-context-v1-client.h"
#include "virtual-keyboard-unstable-v1-client.h"
#include "wlr-output-management-unstable-v1-client.h"
#include "wlr-virtual-pointer-unstable-v1-client.h"

#include <array>
#include <chrono>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#include <filesystem>
#include <fstream>
#include <linux/input-event-codes.h>
#include <stdexcept>
#include <string>
#include <string_view>
#include <sys/mman.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <sys/wait.h>
#include <thread>
#include <unistd.h>
#include <wayland-client.h>
#include <xkbcommon/xkbcommon.h>

// This is only for tests, so it waits for answers and throws when something is
// wrong.

namespace minnow::test {
namespace {

using namespace std::chrono_literals;

bool installed(const std::string &program) {
    return std::system(("command -v " + program + " >/dev/null 2>&1").c_str()) == 0;
}

// Where a program is in PATH, or empty.
std::filesystem::path find_program(const std::string &program) {
    const char *path = std::getenv("PATH"); // NOLINT(concurrency-mt-unsafe)
    std::string_view rest = path != nullptr ? path : "";
    while (!rest.empty()) {
        const auto end = rest.find(':');
        const std::filesystem::path candidate =
            std::filesystem::path(rest.substr(0, end)) / program;
        if (access(candidate.c_str(), X_OK) == 0) {
            return candidate;
        }
        rest = end == std::string_view::npos ? "" : rest.substr(end + 1);
    }
    return {};
}

} // namespace

std::uint32_t Screenshot::at(int x, int y) const {
    return pixels.at(static_cast<std::size_t>(y) * static_cast<std::size_t>(width) +
                     static_cast<std::size_t>(x));
}

struct Desktop::Events {
    template <typename T> static T *keep(void *data, T *object) {
        static_cast<Desktop *>(data)->objects_.push_back(reinterpret_cast<wl_proxy *>(object));
        return object;
    }
    template <typename T> static void drop(void *data, T *object) {
        auto *proxy = reinterpret_cast<wl_proxy *>(object);
        std::erase(static_cast<Desktop *>(data)->objects_, proxy);
        wl_proxy_destroy(proxy);
    }

    static void global(void *data, wl_registry *registry, std::uint32_t name, const char *interface,
                       std::uint32_t) {
        auto *self = static_cast<Desktop *>(data);
        const auto bind = [&](const wl_interface &wanted) {
            return wl_registry_bind(registry, name, &wanted, 1);
        };
        if (std::strcmp(interface, zwlr_output_manager_v1_interface.name) == 0) {
            self->monitors_ =
                static_cast<zwlr_output_manager_v1 *>(bind(zwlr_output_manager_v1_interface));
            zwlr_output_manager_v1_add_listener(keep(data, self->monitors_), &manager, self);
        } else if (std::strcmp(interface, zwlr_virtual_pointer_manager_v1_interface.name) == 0) {
            auto *pointers = static_cast<zwlr_virtual_pointer_manager_v1 *>(
                bind(zwlr_virtual_pointer_manager_v1_interface));
            self->pointer_ =
                zwlr_virtual_pointer_manager_v1_create_virtual_pointer(pointers, nullptr);
            keep(data, self->pointer_);
            zwlr_virtual_pointer_manager_v1_destroy(pointers);
        } else if (std::strcmp(interface, wl_seat_interface.name) == 0) {
            self->seat_ = keep(data, static_cast<wl_seat *>(bind(wl_seat_interface)));
        } else if (std::strcmp(interface, wp_security_context_manager_v1_interface.name) == 0) {
            self->sandboxes_ = keep(data, static_cast<wp_security_context_manager_v1 *>(
                                              bind(wp_security_context_manager_v1_interface)));
        } else if (std::strcmp(interface, zwp_virtual_keyboard_manager_v1_interface.name) == 0) {
            self->keyboards_ = keep(data, static_cast<zwp_virtual_keyboard_manager_v1 *>(
                                              bind(zwp_virtual_keyboard_manager_v1_interface)));
        }
    }
    static void global_remove(void *, wl_registry *, std::uint32_t) {}
    static constexpr wl_registry_listener registry{.global = global,
                                                   .global_remove = global_remove};

    static void add_head(void *data, zwlr_output_manager_v1 *, zwlr_output_head_v1 *head) {
        zwlr_output_head_v1_add_listener(keep(data, head), &Events::head, data);
    }
    static void done(void *data, zwlr_output_manager_v1 *, std::uint32_t serial) {
        static_cast<Desktop *>(data)->monitors_serial_ = serial;
    }
    static void finished(void *, zwlr_output_manager_v1 *) {}
    static constexpr zwlr_output_manager_v1_listener manager{
        .head = add_head, .done = done, .finished = finished};

    static void name(void *data, zwlr_output_head_v1 *head, const char *text) {
        static_cast<Desktop *>(data)->heads_[text] = head;
    }
    static void text(void *, zwlr_output_head_v1 *, const char *) {}
    static void size(void *, zwlr_output_head_v1 *, std::int32_t, std::int32_t) {}
    static void number(void *, zwlr_output_head_v1 *, std::int32_t) {}
    static void mode(void *data, zwlr_output_head_v1 *, zwlr_output_mode_v1 *item) {
        zwlr_output_mode_v1_add_listener(keep(data, item), &Events::item, data);
    }
    static void current_mode(void *, zwlr_output_head_v1 *, zwlr_output_mode_v1 *) {}
    static void scale(void *, zwlr_output_head_v1 *, wl_fixed_t) {}
    static void head_finished(void *data, zwlr_output_head_v1 *head) {
        std::erase_if(static_cast<Desktop *>(data)->heads_,
                      [head](const auto &known) { return known.second == head; });
        drop(data, head);
    }
    static constexpr zwlr_output_head_v1_listener head{
        .name = name,
        .description = text,
        .physical_size = size,
        .mode = mode,
        .enabled = number,
        .current_mode = current_mode,
        .position = size,
        .transform = number,
        .scale = scale,
        .finished = head_finished,
        .make = text,
        .model = text,
        .serial_number = text,
        .adaptive_sync = [](void *, zwlr_output_head_v1 *, std::uint32_t) {},
    };

    static constexpr zwlr_output_mode_v1_listener item{
        .size = [](void *, zwlr_output_mode_v1 *, std::int32_t, std::int32_t) {},
        .refresh = [](void *, zwlr_output_mode_v1 *, std::int32_t) {},
        .preferred = [](void *, zwlr_output_mode_v1 *) {},
        .finished = drop<zwlr_output_mode_v1>,
    };

    template <int result> static void applied(void *data, zwlr_output_configuration_v1 *) {
        static_cast<Desktop *>(data)->applied_ = result;
    }
    static constexpr zwlr_output_configuration_v1_listener change{
        .succeeded = applied<1>, .failed = applied<2>, .cancelled = applied<3>};
};

bool Desktop::can_share() {
    return *PRETEND_CARD != 0 && access("/dev/udmabuf", R_OK | W_OK) == 0;
}

namespace {

// Whether the compositor at this socket offers what a test needs to control it.
bool can_control(const char *socket) {
    wl_display *display = wl_display_connect(socket);
    if (display == nullptr) {
        return false;
    }
    struct Found {
        bool monitors = false, pointer = false;
    } found;
    static constexpr wl_registry_listener listener{
        .global =
            [](void *data, wl_registry *, std::uint32_t, const char *interface, std::uint32_t) {
                auto *found = static_cast<Found *>(data);
                found->monitors |=
                    std::strcmp(interface, zwlr_output_manager_v1_interface.name) == 0;
                found->pointer |=
                    std::strcmp(interface, zwlr_virtual_pointer_manager_v1_interface.name) == 0;
            },
        .global_remove = [](void *, wl_registry *, std::uint32_t) {},
    };
    wl_registry *registry = wl_display_get_registry(display);
    wl_registry_add_listener(registry, &listener, &found);
    const bool answered = wl_display_roundtrip(display) >= 0;
    wl_registry_destroy(registry);
    wl_display_disconnect(display);
    return answered && found.monitors && found.pointer;
}

} // namespace

std::unique_ptr<Desktop> Desktop::start(const std::string &compositor, int monitors,
                                        const Desktop *outer, bool focus_follows_mouse,
                                        Drawing drawing) {
    if (!installed(compositor)) {
        return nullptr;
    }
    std::unique_ptr<Desktop> self(new Desktop);
    auto pattern = (std::filesystem::temp_directory_path() / "minnow-desktop-XXXXXX").string();
    if (mkdtemp(pattern.data()) == nullptr) {
        throw std::runtime_error("cannot create a folder");
    }
    self->folder_ = pattern;
    self->width_ = 1280 * monitors;
    self->height_ = 720;

    std::ofstream config(self->folder_ / "config");
    config << "xwayland disable\n"
              "default_border none\n"
              "focus_follows_mouse "
           << (focus_follows_mouse ? "yes" : "no")
           << "\n"
              "swaybg_command -\n";
    for (int i = 0; i < monitors; ++i) {
        config << "output HEADLESS-" << i + 1 << " resolution 1280x720 position " << i * 1280
               << " 0\n";
    }
    config.close();
    std::ofstream(self->folder_ / "rc.xml")
        << "<labwc_config><focus><followMouse>" << (focus_follows_mouse ? "yes" : "no")
        << "</followMouse></focus><desktops><popupTime>0</popupTime>"
           "<names><name>first</name><name>second</name></names></desktops></labwc_config>\n";

    std::ofstream(self->folder_ / "config.kdl")
        << "hotkey-overlay { skip-at-startup; }\n"
           "prefer-no-csd\n"
        << (focus_follows_mouse ? "input { focus-follows-mouse; }\n" : "");

    self->launch(compositor, monitors, outer, drawing);

    const auto deadline = std::chrono::steady_clock::now() + 20s;
    while (self->display_ == nullptr) {
        if (std::chrono::steady_clock::now() > deadline || kill(self->process_, 0) != 0) {
            std::ifstream text(self->folder_ / "log");
            throw std::runtime_error(compositor + " did not start: " +
                                     std::string(std::istreambuf_iterator<char>(text), {}));
        }
        // A compositor may make more than one socket, and not every one lets a test control it.
        // The first one that does is used, and no connection is left open behind it.
        for (const auto &entry : std::filesystem::directory_iterator(self->folder_)) {
            const auto name = entry.path().filename().string();
            if (self->display_ == nullptr && name.starts_with("wayland-") &&
                !name.ends_with(".lock") && can_control(entry.path().c_str())) {
                self->display_ = wl_display_connect(entry.path().c_str());
                if (self->display_ != nullptr) {
                    self->socket_ = entry.path().string();
                }
            }
        }
        std::this_thread::sleep_for(10ms);
    }
    self->connect();
    return self;
}

void Desktop::launch(const std::string &compositor, int monitors, const Desktop *outer,
                     Drawing drawing) {
    const auto folder = folder_.string(), file = folder + "/config", log = folder + "/log";
    const auto count = std::to_string(monitors);
    // Distributions give sway and labwc the capability to raise their priority, and then
    // the loader ignores LD_PRELOAD. A copy has no capabilities, so the pretended card
    // is loaded into that.
    std::string program = compositor;
    if (drawing == Drawing::shared) {
        const auto found = find_program(compositor);
        if (found.empty()) {
            throw std::runtime_error("cannot find " + compositor);
        }
        program = (folder_ / compositor).string();
        std::filesystem::copy_file(found, program);
    }
    int stop[2], started[2];
    if (pipe2(stop, O_CLOEXEC) != 0 || pipe2(started, O_CLOEXEC) != 0) {
        throw std::runtime_error("cannot create a pipe");
    }
    guard_ = fork();
    if (guard_ == 0) {
        close(stop[1]);
        const pid_t process = fork();
        if (process != 0) {
            // Ctrl+C in a terminal goes to all of them.
            std::signal(SIGINT, SIG_IGN);
            (void)!write(started[1], &process, sizeof(process));
            char byte = 0;
            (void)!read(stop[0], &byte, 1);
            kill(process, SIGKILL);
            waitpid(process, nullptr, 0);
            std::error_code ignored;
            std::filesystem::remove_all(folder_, ignored);
            _exit(0);
        }
        for (const char *name :
             {"WAYLAND_DISPLAY", "WAYLAND_SOCKET", "DISPLAY", "SWAYSOCK",
              "DBUS_SESSION_BUS_ADDRESS", "XDG_CONFIG_HOME", "XDG_CONFIG_DIRS", "LD_PRELOAD"}) {
            unsetenv(name);
        }
        for (const auto &[name, value] :
             std::initializer_list<std::pair<const char *, const char *>>{
                 {"XDG_RUNTIME_DIR", folder.c_str()},
                 {"HOME", folder.c_str()},
                 {"WLR_BACKENDS", "headless"},
                 {"WLR_RENDERER", drawing == Drawing::cpu ? "pixman" : "gles2"},
                 {"WLR_LIBINPUT_NO_DEVICES", "1"},
                 {"WLR_HEADLESS_OUTPUTS", count.c_str()}}) {
            setenv(name, value, 1);
        }
        if (drawing == Drawing::shared) {
            setenv("WLR_RENDERER_FORCE_SOFTWARE", "1", 1);
            setenv("LD_PRELOAD", PRETEND_CARD, 1);
        }
        if (outer != nullptr) {
            setenv("WAYLAND_DISPLAY", outer->socket(), 1);
            setenv("LIBGL_ALWAYS_SOFTWARE", "1", 1);
        }
        const int output = open(log.c_str(), O_WRONLY | O_CREAT | O_CLOEXEC, 0600);
        dup2(output, 1);
        dup2(output, 2);
        if (compositor == "sway") {
            execlp(program.c_str(), "sway", "--unsupported-gpu", "--config", file.c_str(), nullptr);
        } else if (compositor == "niri") {
            execlp("niri", "niri", "--config", (folder + "/config.kdl").c_str(), nullptr);
        } else {
            execlp(program.c_str(), compositor.c_str(), "-C", folder.c_str(), nullptr);
        }
        std::perror(compositor.c_str());
        _exit(127);
    }
    close(stop[0]);
    close(started[1]);
    guard_pipe_ = stop[1];
    const auto length = read(started[0], &process_, sizeof(process_));
    close(started[0]);
    if (length != sizeof(process_)) {
        throw std::runtime_error("cannot start " + compositor);
    }
}

std::string Desktop::sandbox(const std::string &app_id) {
    if (sandboxes_ == nullptr) {
        throw std::runtime_error("the compositor knows no sandboxes");
    }
    const auto path = (folder_ / ("sandbox-" + std::to_string(sandbox_ends_.size()))).string();
    sockaddr_un address{.sun_family = AF_UNIX, .sun_path = {}};
    path.copy(address.sun_path, sizeof(address.sun_path) - 1);
    const int listener = ::socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
    int ends[2];
    if (listener < 0 ||
        ::bind(listener, reinterpret_cast<const sockaddr *>(&address), sizeof(address)) != 0 ||
        listen(listener, 4) != 0 || pipe2(ends, O_CLOEXEC) != 0) {
        throw std::runtime_error("cannot make a socket for a sandbox");
    }
    auto *context = wp_security_context_manager_v1_create_listener(sandboxes_, listener, ends[0]);
    wp_security_context_v1_set_sandbox_engine(context, "org.flatpak");
    wp_security_context_v1_set_app_id(context, app_id.c_str());
    wp_security_context_v1_commit(context);
    wp_security_context_v1_destroy(context);
    sync();
    close(listener);
    close(ends[0]);
    sandbox_ends_.push_back(ends[1]);
    return path;
}

void Desktop::connect() {
    registry_ = Events::keep(this, wl_display_get_registry(display_));
    wl_registry_add_listener(registry_, &Events::registry, this);
    sync();
    sync();
    if (monitors_ == nullptr || pointer_ == nullptr) {
        throw std::runtime_error("the compositor cannot be controlled by a test");
    }
}

void Desktop::sync() const {
    if (wl_display_roundtrip(display_) < 0) {
        throw std::runtime_error("the compositor is gone");
    }
}

Desktop::~Desktop() {
    xkb_state_unref(keys_);
    xkb_keymap_unref(keymap_);
    xkb_context_unref(xkb_);
    for (auto *object : objects_) {
        wl_proxy_destroy(object);
    }
    if (display_ != nullptr) {
        wl_display_disconnect(display_);
    }
    for (const int end : sandbox_ends_) {
        close(end);
    }
    if (guard_ > 0) {
        // Closing it is not enough, because later guards have a copy.
        (void)!write(guard_pipe_, "", 1);
        close(guard_pipe_);
        waitpid(guard_, nullptr, 0);
    }
}

void Desktop::signal(int number) const {
    kill(process_, number);
}

void Desktop::set_monitor(const std::string &name, bool enabled, double scale,
                          std::int32_t transform) {
    // Another change at the same moment cancels ours, so it may take a few tries.
    for (int tries = 0; tries < 20; ++tries) {
        sync();
        auto *change = zwlr_output_manager_v1_create_configuration(monitors_, monitors_serial_);
        zwlr_output_configuration_v1_add_listener(change, &Events::change, this);
        for (const auto &[known, head] : heads_) {
            if (known != name) {
                zwlr_output_configuration_head_v1_destroy(
                    zwlr_output_configuration_v1_enable_head(change, head));
            } else if (enabled) {
                auto *settings = zwlr_output_configuration_v1_enable_head(change, head);
                zwlr_output_configuration_head_v1_set_scale(settings, wl_fixed_from_double(scale));
                zwlr_output_configuration_head_v1_set_transform(settings, transform);
                zwlr_output_configuration_head_v1_destroy(settings);
            } else {
                zwlr_output_configuration_v1_disable_head(change, head);
            }
        }
        applied_ = 0;
        zwlr_output_configuration_v1_apply(change);
        while (applied_ == 0) {
            sync();
        }
        zwlr_output_configuration_v1_destroy(change);
        if (applied_ == 1) {
            return;
        }
    }
    throw std::runtime_error("the monitor " + name + " cannot be changed");
}

void Desktop::move_pointer(int x, int y) {
    zwlr_virtual_pointer_v1_motion_absolute(
        pointer_, 0, static_cast<std::uint32_t>(x), static_cast<std::uint32_t>(y),
        static_cast<std::uint32_t>(width_), static_cast<std::uint32_t>(height_));
    zwlr_virtual_pointer_v1_frame(pointer_);
    sync();
}

void Desktop::press(std::uint32_t button, bool pressed) {
    zwlr_virtual_pointer_v1_button(pointer_, 0, button, pressed ? 1 : 0);
    zwlr_virtual_pointer_v1_frame(pointer_);
    sync();
}

void Desktop::scroll(double distance, int clicks) {
    zwlr_virtual_pointer_v1_axis_source(pointer_, WL_POINTER_AXIS_SOURCE_WHEEL);
    zwlr_virtual_pointer_v1_axis_discrete(pointer_, 0, WL_POINTER_AXIS_VERTICAL_SCROLL,
                                          wl_fixed_from_double(distance), clicks);
    zwlr_virtual_pointer_v1_frame(pointer_);
    sync();
}

void Desktop::add_keyboard() {
    if (keyboards_ == nullptr || seat_ == nullptr) {
        throw std::runtime_error("the compositor takes no keyboard from a test");
    }
    const xkb_rule_names names{.rules = "evdev",
                               .model = "pc105",
                               .layout = "us,de",
                               .variant = nullptr,
                               .options = nullptr};
    xkb_ = xkb_context_new(XKB_CONTEXT_NO_FLAGS);
    keymap_ = xkb_keymap_new_from_names(xkb_, &names, XKB_KEYMAP_COMPILE_NO_FLAGS);
    keys_ = xkb_state_new(keymap_);
    const std::unique_ptr<char, void (*)(void *)> text(
        xkb_keymap_get_as_string(keymap_, XKB_KEYMAP_FORMAT_TEXT_V1), std::free);
    const auto size = std::strlen(text.get()) + 1;
    const int file = memfd_create("keymap", MFD_CLOEXEC);
    if (write(file, text.get(), size) != static_cast<ssize_t>(size)) {
        throw std::runtime_error("cannot write a keymap");
    }
    keyboard_ = Events::keep(
        this, zwp_virtual_keyboard_manager_v1_create_virtual_keyboard(keyboards_, seat_));
    zwp_virtual_keyboard_v1_keymap(keyboard_, WL_KEYBOARD_KEYMAP_FORMAT_XKB_V1, file,
                                   static_cast<std::uint32_t>(size));
    sync();
    close(file);
}

void Desktop::send_modifiers() {
    zwp_virtual_keyboard_v1_modifiers(
        keyboard_, xkb_state_serialize_mods(keys_, XKB_STATE_MODS_DEPRESSED),
        xkb_state_serialize_mods(keys_, XKB_STATE_MODS_LATCHED),
        xkb_state_serialize_mods(keys_, XKB_STATE_MODS_LOCKED),
        xkb_state_serialize_layout(keys_, XKB_STATE_LAYOUT_EFFECTIVE));
}

void Desktop::key(std::uint32_t code, bool pressed) {
    if (keyboard_ == nullptr) {
        add_keyboard();
    }
    zwp_virtual_keyboard_v1_key(keyboard_, 0, code, pressed ? 1 : 0);
    // Xkb counts from 8.
    if (xkb_state_update_key(keys_, code + 8, pressed ? XKB_KEY_DOWN : XKB_KEY_UP) != 0) {
        send_modifiers();
    }
    sync();
}

void Desktop::tap(std::uint32_t code) {
    key(code, true);
    key(code, false);
}

void Desktop::type(std::string_view text) {
    for (const char letter : text) {
        const auto wanted = xkb_utf32_to_keysym(static_cast<unsigned char>(letter));
        bool found = false;
        for (auto code = xkb_keymap_min_keycode(keymap_);
             !found && code <= xkb_keymap_max_keycode(keymap_); ++code) {
            for (xkb_level_index_t level = 0;
                 !found && level < std::min(2U, xkb_keymap_num_levels_for_key(keymap_, code, 0));
                 ++level) {
                const xkb_keysym_t *symbols = nullptr;
                found = xkb_keymap_key_get_syms_by_level(keymap_, code, 0, level, &symbols) == 1 &&
                        *symbols == wanted;
                if (found) {
                    if (level == 1) {
                        key(KEY_LEFTSHIFT, true);
                    }
                    tap(code - 8);
                    if (level == 1) {
                        key(KEY_LEFTSHIFT, false);
                    }
                }
            }
        }
        if (!found) {
            throw std::runtime_error("there is no key for a letter");
        }
    }
}

void Desktop::use_layout(std::uint32_t index) {
    xkb_state_update_mask(keys_, 0, 0, xkb_state_serialize_mods(keys_, XKB_STATE_MODS_LOCKED), 0, 0,
                          index);
    send_modifiers();
    sync();
}

Screenshot Desktop::screenshot(const std::string &monitor) const {
    const auto command = "WAYLAND_DISPLAY='" + socket_ + "' grim -t ppm -o " + monitor + " -";
    auto *pipe = popen(command.c_str(), "re");
    if (pipe == nullptr) {
        throw std::runtime_error("cannot run grim");
    }
    Screenshot result;
    int most = 0;
    if (std::fscanf(pipe, "P6 %d %d %d", &result.width, &result.height, &most) != 3) {
        pclose(pipe);
        throw std::runtime_error("grim gave no picture");
    }
    std::fgetc(pipe);
    result.pixels.resize(static_cast<std::size_t>(result.width) *
                         static_cast<std::size_t>(result.height));
    for (auto &pixel : result.pixels) {
        std::array<unsigned char, 3> color{};
        if (std::fread(color.data(), 1, 3, pipe) != 3) {
            break;
        }
        pixel =
            0xff000000U | std::uint32_t{color[0]} << 16 | std::uint32_t{color[1]} << 8 | color[2];
    }
    pclose(pipe);
    return result;
}

} // namespace minnow::test
