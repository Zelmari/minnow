#include "wayland/connection.hpp"

#include "wayland/clipboard_device.hpp"
#include "wayland/internal.hpp"
#include "wayland/output.hpp"
#include "wayland/seat.hpp"

#include <algorithm>
#include <cerrno>
#include <cstdarg>
#include <cstring>
#include <fcntl.h>
#include <poll.h>
#include <sys/epoll.h>

namespace minnow::wayland {
namespace {

// For a compositor that hangs while the program ends.
constexpr auto last_patience = std::chrono::seconds(1);

struct Known {
    const wl_interface *interface;
    std::uint32_t newest; // the highest version this code was written for
    // What it was called before it became a standard. The messages are the same,
    // so the code for the new one also works with the old one.
    const wl_interface *former = nullptr;
};

// In the order of the enum.
constexpr std::array<Known, protocol_count> known{{
    {&xdg_activation_v1_interface, 1},
    {&ext_background_effect_manager_v1_interface, 1},
    {&ext_data_control_manager_v1_interface, 1, &zwlr_data_control_manager_v1_interface},
    {&wp_cursor_shape_manager_v1_interface, 1},
    {&zxdg_decoration_manager_v1_interface, 1},
    {&wp_fractional_scale_manager_v1_interface, 1},
    {&zwp_idle_inhibit_manager_v1_interface, 1},
    {&ext_idle_notifier_v1_interface, 2},
    {&ext_image_copy_capture_manager_v1_interface, 1},
    {&zwlr_layer_shell_v1_interface, 4},
    {&zwlr_output_power_manager_v1_interface, 1},
    {&ext_session_lock_manager_v1_interface, 1},
    {&wp_single_pixel_buffer_manager_v1_interface, 1},
    {&zwp_text_input_manager_v3_interface, 1},
    {&wp_viewporter_interface, 1},
    {&ext_foreign_toplevel_image_capture_source_manager_v1_interface, 1},
    {&zxdg_output_manager_v1_interface, 3},
    {&xdg_wm_base_interface, 6},
}};
constexpr std::uint32_t compositor_version = 6;
constexpr std::uint32_t compositor_required = 4; // for damage in real pixels
constexpr std::uint32_t seat_version = 9;
constexpr std::uint32_t output_version = 4;

std::size_t index(Protocol protocol) noexcept {
    return static_cast<std::size_t>(protocol);
}

// libwayland only prints the text that comes with a protocol error.
std::string &last_message() {
    static std::string message;
    return message;
}

[[gnu::format(printf, 1, 0)]] void keep_message(const char *format, va_list arguments) {
    std::array<char, 512> text;
    std::vsnprintf(text.data(), text.size(), format, arguments);
    if (std::strstr(text.data(), ": error ") == nullptr) {
        std::fprintf(stderr, "minnow: Wayland: %s", text.data());
        return;
    }
    last_message() = text.data();
    std::erase(last_message(), '\n');
}

Result<wl_display *> open_display(const char *socket) {
    auto *display = wl_display_connect(socket);
    if (display == nullptr) {
        return system_failure("Could not connect to a Wayland compositor", errno);
    }
    return display;
}

} // namespace

void destroy_object(void *object) noexcept {
    auto *proxy = static_cast<wl_proxy *>(object);
    const auto *interface = wl_proxy_get_interface(proxy);
    for (int i = 0; i < interface->method_count; ++i) {
        const auto &method = interface->methods[i];
        const std::string_view name = method.name;
        if (name != "destroy" && name != "release") {
            continue;
        }
        // The signature starts with the version that added the request.
        char *arguments = nullptr;
        const auto since = std::strtoul(method.signature, &arguments, 10);
        if (*arguments == '\0' && wl_proxy_get_version(proxy) >= since) {
            wl_proxy_marshal_flags(proxy, static_cast<std::uint32_t>(i), nullptr,
                                   wl_proxy_get_version(proxy), WL_MARSHAL_FLAG_DESTROY);
            return;
        }
    }
    wl_proxy_destroy(proxy);
}

std::string cut(std::string_view text, std::size_t bytes) {
    if (text.size() > bytes) {
        // Bytes that look like 10xxxxxx continue a character.
        while (bytes > 0 && (static_cast<unsigned char>(text[bytes]) & 0xc0) == 0x80) {
            --bytes;
        }
        text = text.substr(0, bytes);
    }
    return std::string(text);
}

struct Connection::Internal::Events {
    static void global(Internal &self, std::uint32_t name, const char *interface,
                       std::uint32_t version) {
        // References to elements must survive listeners that look things up.
        const Global added{.name = name, .version = version, .interface = interface};
        self.connection.globals_.push_back(added);
        self.add_global(added);
    }
    static void global_remove(Internal &self, std::uint32_t name) { self.remove_global(name); }

    static void ping(Internal &self, std::uint32_t serial) {
        xdg_wm_base_pong(self.manager<xdg_wm_base>(), serial);
    }

    static void capabilities(Internal &self, std::uint32_t flags) {
        const bool blur = (flags & EXT_BACKGROUND_EFFECT_MANAGER_V1_CAPABILITY_BLUR) != 0;
        if (std::exchange(self.connection.can_blur_, blur) != blur) {
            self.connection.on_support_changed.emit();
        }
    }

    static void synced(Sync &sync, std::uint32_t) {
        auto &syncs = sync.internal.syncs;
        const auto found =
            std::ranges::find(syncs, &sync, [](const auto &item) { return item.get(); });
        const auto callback = std::move(sync.callback);
        syncs.erase(found);
        callback();
    }

    static constexpr wl_registry_listener registry{
        .global = Callback<global>::call,
        .global_remove = Callback<global_remove>::call,
    };
    static constexpr xdg_wm_base_listener shell{.ping = Callback<ping>::call};
    static constexpr ext_background_effect_manager_v1_listener effects{
        .capabilities = Callback<capabilities>::call};
    static constexpr wl_callback_listener sync{.done = Callback<synced>::call};
};

Connection::Connection(Loop &loop, wl_display *display)
    : loop_(loop), display_(display), internal_(std::make_unique<Internal>(*this)) {}

Connection::~Connection() {
    if (!lost_) {
        wl_display_flush(display_);
        if (internal_->wait_at_end) {
            internal_->wait_for_compositor();
        }
    }
    internal_.reset();
    wl_display_disconnect(display_);
}

void Connection::Internal::wait_for_compositor() const {
    auto *display = connection.display_;
    // A queue of its own, so that nobody hears of any other event here.
    const std::unique_ptr<wl_event_queue, void (*)(wl_event_queue *)> queue(
        wl_display_create_queue(display), wl_event_queue_destroy);
    const std::unique_ptr<void, void (*)(void *)> wrapper(wl_proxy_create_wrapper(display),
                                                          wl_proxy_wrapper_destroy);
    if (!queue || !wrapper) {
        return;
    }
    wl_proxy_set_queue(static_cast<wl_proxy *>(wrapper.get()), queue.get());
    bool answered = false;
    constexpr wl_callback_listener listener{.done = [](void *data, wl_callback *, std::uint32_t) {
        *static_cast<bool *>(data) = true;
    }};
    const Owned<wl_callback> sync(wl_display_sync(static_cast<wl_display *>(wrapper.get())));
    wl_callback_add_listener(sync.get(), &listener, &answered);

    const auto end = Loop::Clock::now() + last_patience;
    while (!answered) {
        while (wl_display_prepare_read_queue(display, queue.get()) != 0) {
            if (wl_display_dispatch_queue_pending(display, queue.get()) < 0) {
                return;
            }
        }
        if (answered) {
            wl_display_cancel_read(display);
            return;
        }
        const bool blocked = wl_display_flush(display) < 0 && errno == EAGAIN;
        pollfd item{.fd = wl_display_get_fd(display),
                    .events = static_cast<short>(blocked ? POLLIN | POLLOUT : POLLIN),
                    .revents = 0};
        const auto left = std::chrono::ceil<std::chrono::milliseconds>(end - Loop::Clock::now());
        const int count = left.count() > 0 ? poll(&item, 1, static_cast<int>(left.count())) : 0;
        if (count <= 0 && !(count < 0 && errno == EINTR)) {
            wl_display_cancel_read(display);
            return;
        }
        if (count < 0 || (item.revents & ~POLLOUT) == 0) {
            wl_display_cancel_read(display);
        } else if (wl_display_read_events(display) < 0) {
            return;
        }
        if (wl_display_dispatch_queue_pending(display, queue.get()) < 0) {
            return;
        }
    }
}

Connection::Internal::Internal(Connection &connection) : connection(connection) {}

Connection::Internal::~Internal() {
    for (const auto &manager : managers) {
        if (manager.proxy != nullptr) {
            wl_proxy_destroy(manager.proxy);
        }
    }
}

Result<std::unique_ptr<Connection>> Connection::connect(Loop &loop, const char *socket) {
    const auto display = open_display(socket);
    if (!display) {
        return std::unexpected(display.error());
    }
    return start(loop, *display);
}

Result<Fd> Connection::open_socket() {
    const auto display = open_display(nullptr);
    if (!display) {
        return std::unexpected(display.error());
    }
    Fd socket(fcntl(wl_display_get_fd(*display), F_DUPFD_CLOEXEC, 3));
    wl_display_disconnect(*display);
    if (!socket) {
        return system_failure("Could not keep a Wayland connection", errno);
    }
    return socket;
}

Result<std::unique_ptr<Connection>> Connection::connect(Loop &loop, Fd socket) {
    auto *display = wl_display_connect_to_fd(socket.release());
    if (display == nullptr) {
        return system_failure("Could not use a Wayland connection", errno);
    }
    return start(loop, display);
}

Result<std::unique_ptr<Connection>> Connection::start(Loop &loop, wl_display *display) {
    wl_log_set_handler_client(keep_message);
    auto connection = std::unique_ptr<Connection>(new Connection(loop, display));
    if (auto started = connection->internal_->start(); !started) {
        return std::unexpected(std::move(started.error()));
    }
    return connection;
}

Result<void> Connection::Internal::start() {
    auto watched = connection.loop_.watch(wl_display_get_fd(connection.display_), EPOLLIN,
                                          [this](std::uint32_t events) { readable(events); });
    if (!watched) {
        return std::unexpected(std::move(watched.error()));
    }
    watch = std::move(*watched);
    hook = connection.loop_.on_prepare([this] { prepare(); });
    registry.reset(wl_display_get_registry(connection.display_));
    wl_registry_add_listener(registry.get(), &Events::registry, this);
    // The first answer comes after all globals, the second after what they said
    // when they were bound.
    connection.after_sync([this] {
        connection.after_sync([this] {
            if (compositor == nullptr || shm == nullptr) {
                connection.on_problem.emit(
                    Error{"This compositor is too old: Minnow needs wl_compositor version 4 and "
                          "wl_shm",
                          0});
            }
            connection.ready_ = true;
            connection.on_ready.emit();
        });
    });
    return {};
}

void Connection::Internal::readable(std::uint32_t events) {
    if ((events & (EPOLLIN | EPOLLHUP | EPOLLERR)) == 0) {
        return; // Writable again. prepare() sends the rest.
    }
    auto *display = connection.display_;
    while (wl_display_prepare_read(display) != 0) {
        if (wl_display_dispatch_pending(display) < 0) {
            return lose();
        }
    }
    if (wl_display_read_events(display) < 0 || wl_display_dispatch_pending(display) < 0) {
        lose();
    }
}

void Connection::Internal::prepare() {
    deliver();
    // Updating a window may schedule another one, which is then handled as well.
    for (std::size_t i = 0; i < scheduled.size(); ++i) {
        auto *window = scheduled[i];
        if (window == nullptr) {
            continue;
        }
        window->scheduled_ = false;
        if (window->configured_ && std::exchange(window->news_, false)) {
            window->owner_.resized();
        }
        // The owner may have hidden or destroyed it.
        if (scheduled[i] == window) {
            scheduled[i] = nullptr;
            window->update();
        }
    }
    scheduled.clear();
    deliver();
    // The library may have queued events for us while it waited for its own.
    if (wl_display_dispatch_pending(connection.display_) < 0) {
        return lose();
    }
    flush();
}

void Connection::Internal::flush() {
    if (wl_display_flush(connection.display_) >= 0) {
        if (std::exchange(writing_blocked, false)) {
            watch.change(EPOLLIN);
        }
        return;
    }
    // If the compositor has closed the connection, its reason can still be read.
    if (errno == EAGAIN && !std::exchange(writing_blocked, true)) {
        watch.change(EPOLLIN | EPOLLOUT);
    }
}

void Connection::Internal::lose() {
    auto *display = connection.display_;
    const int code = wl_display_get_error(display);
    Error error{"The compositor has closed the connection", code};
    if (code == EPROTO) {
        const wl_interface *interface = nullptr;
        std::uint32_t id = 0;
        const auto number = wl_display_get_protocol_error(display, &interface, &id);
        error.message = "The compositor has refused a request from Minnow: " +
                        (last_message().empty()
                             ? std::string(interface != nullptr ? interface->name : "unknown") +
                                   " error " + std::to_string(number)
                             : std::exchange(last_message(), {}));
    } else if (code != 0 && code != EPIPE && code != ECONNRESET) {
        error.message += std::string(": ") + std::strerror(code);
    }
    connection.lost_ = true;
    watch = {};
    hook = {};
    while (!windows.empty()) {
        windows.back()->hide();
    }
    scheduled.clear();
    closed.clear();
    seats.clear();
    syncs.clear();
    // The connection may be destroyed by this.
    connection.on_lost.emit(error);
}

void Connection::Internal::deliver_closed() {
    while (!closed.empty()) {
        auto *window = closed.front();
        closed.erase(closed.begin());
        window->owner_.closed();
    }
}

// Tells everyone what has happened. Their replies may be the reason for more.
void Connection::Internal::deliver() {
    for (;;) {
        if (std::exchange(keyboards_outdated, false)) {
            update_keyboards();
        } else if (!closed.empty()) {
            deliver_closed();
        } else if (!problems.empty()) {
            const auto error = std::move(problems.front());
            problems.erase(problems.begin());
            connection.on_problem.emit(error);
        } else {
            return;
        }
    }
}

void Connection::Internal::problem(Error error) {
    problems.push_back(std::move(error));
    connection.loop_.defer([] {});
}

wl_proxy *Connection::Internal::manager(Protocol protocol) {
    auto &manager = managers[index(protocol)];
    if (manager.version == 0 || connection.lost_) {
        return nullptr;
    }
    if (manager.proxy == nullptr) {
        const auto &[interface, newest, former] = known[index(protocol)];
        manager.proxy = static_cast<wl_proxy *>(
            wl_registry_bind(registry.get(), manager.name, manager.former ? former : interface,
                             std::min(manager.version, newest)));
        if (protocol == Protocol::xdg_shell) {
            xdg_wm_base_add_listener(reinterpret_cast<xdg_wm_base *>(manager.proxy), &Events::shell,
                                     this);
        } else if (protocol == Protocol::background_effect) {
            ext_background_effect_manager_v1_add_listener(
                reinterpret_cast<ext_background_effect_manager_v1 *>(manager.proxy),
                &Events::effects, this);
        }
    }
    return manager.proxy;
}

std::uint32_t Connection::Internal::manager_version(Protocol protocol) const noexcept {
    return std::min(managers[index(protocol)].version, known[index(protocol)].newest);
}

std::unexpected<Error> Connection::Internal::missing(std::string_view what,
                                                     Protocol protocol) const {
    if (connection.lost_) {
        return failure(std::string(what) + " needs a compositor, and the connection is closed");
    }
    return failure(std::string(what) + " needs the Wayland protocol " +
                   known[index(protocol)].interface->name + ", which this compositor lacks");
}

void Connection::Internal::add_global(const Global &global) {
    const std::string_view interface = global.interface;
    const auto bind = [&](const wl_interface &type, std::uint32_t newest) {
        return wl_registry_bind(registry.get(), global.name, &type,
                                std::min(global.version, newest));
    };
    if (interface == wl_compositor_interface.name) {
        if (compositor == nullptr && global.version >= compositor_required) {
            compositor.reset(
                static_cast<wl_compositor *>(bind(wl_compositor_interface, compositor_version)));
        }
    } else if (interface == wl_shm_interface.name) {
        if (shm == nullptr) {
            shm.reset(static_cast<wl_shm *>(bind(wl_shm_interface, 1)));
        }
    } else if (interface == wl_output_interface.name) {
        outputs.push_back(std::make_unique<Output>(
            *this, global.name,
            static_cast<wl_output *>(bind(wl_output_interface, output_version))));
    } else if (interface == wl_seat_interface.name) {
        seats.push_back(std::make_unique<Seat>(
            *this, global.name, static_cast<wl_seat *>(bind(wl_seat_interface, seat_version))));
        keyboards_changed();
    } else {
        for (std::size_t i = 0; i < known.size(); ++i) {
            const bool former = known[i].former != nullptr && interface == known[i].former->name;
            if (!former && interface != known[i].interface->name) {
                continue;
            }
            // The standard one replaces the former one, unless that is in use.
            if (const auto &present = managers[i];
                present.version != 0 && (former || !present.former || present.proxy != nullptr)) {
                continue;
            }
            managers[i] = {
                .proxy = nullptr, .name = global.name, .version = global.version, .former = former};
            const auto protocol = static_cast<Protocol>(i);
            if (protocol == Protocol::xdg_output) {
                for (const auto &output : outputs) {
                    output->describe();
                }
            } else if (protocol == Protocol::background_effect) {
                manager(protocol); // It tells whether blur works.
            }
            if (connection.ready_) {
                connection.on_support_changed.emit();
            }
        }
    }
    connection.on_global_added.emit(global);
}

void Connection::Internal::remove_global(std::uint32_t name) {
    auto &globals = connection.globals_;
    const auto found = std::ranges::find(globals, name, &Global::name);
    if (found == globals.end()) {
        return;
    }
    const Global removed = std::move(*found);
    globals.erase(found);
    if (const auto output =
            std::ranges::find(outputs, name, [](const auto &item) { return item->global; });
        output != outputs.end()) {
        const auto gone = std::move(*output);
        outputs.erase(output);
        gone->remove();
    }
    if (auto *gone = seat(name)) {
        // While it is still in the list, so that it hears of windows that their
        // owners hide in reply.
        gone->leave();
        const bool had_keyboard = gone->has_keyboard();
        std::erase_if(seats, [gone](const auto &item) { return item.get() == gone; });
        if (had_keyboard) {
            connection.on_keyboard_changed.emit();
        }
    }
    for (std::size_t i = 0; i < managers.size(); ++i) {
        auto &manager = managers[i];
        if (manager.version == 0 || manager.name != name) {
            continue;
        }
        // Objects made with it stay valid. The compositor need not know, and one
        // of these must not be destroyed before them.
        if (manager.proxy != nullptr) {
            wl_proxy_destroy(manager.proxy);
        }
        manager = {};
        if (static_cast<Protocol>(i) == Protocol::background_effect) {
            connection.can_blur_ = false;
        }
        connection.on_support_changed.emit();
    }
    connection.on_global_removed.emit(removed);
}

bool Connection::has_keyboard() const noexcept {
    return std::ranges::any_of(internal_->seats,
                               [](const auto &seat) { return seat->has_keyboard(); });
}

Seat *Connection::Internal::seat(std::uint32_t name) const noexcept {
    const auto found =
        std::ranges::find(seats, name, [](const auto &item) { return item->name(); });
    return found == seats.end() ? nullptr : found->get();
}

void Connection::Internal::window_shown(Window &window) {
    windows.push_back(&window);
    std::erase(closed, &window);
    keyboards_changed();
}

void Connection::Internal::window_hidden(Window &window) noexcept {
    std::erase(windows, &window);
    // Only its place is cleared, because prepare() may be going through this.
    std::ranges::replace(scheduled, &window, nullptr);
    window.scheduled_ = false;
    for (const auto &seat : seats) {
        seat->forget(window);
    }
    keyboards_changed();
}

void Connection::Internal::schedule(Window &window) {
    if (!window.scheduled_) {
        window.scheduled_ = true;
        scheduled.push_back(&window);
        // Makes sure that prepare() runs once more, whoever is asking.
        connection.loop_.defer([] {});
    }
}

void Connection::Internal::tell_closed(Window &window) {
    closed.push_back(&window);
    connection.loop_.defer([] {});
}

void Connection::Internal::keyboards_changed() {
    if (!std::exchange(keyboards_outdated, true)) {
        connection.loop_.defer([] {});
    }
}

void Connection::Internal::update_keyboards() {
    // Not when a popup goes, because another one may take its place at once.
    for (auto *window : windows) {
        window->take_keyboard_back();
    }
    const bool wanted =
        std::ranges::any_of(windows, [](const auto *window) { return window->wants_keyboard(); });
    for (const auto &seat : seats) {
        seat->want_keyboard(wanted);
        seat->route_keys();
    }
}

bool Connection::Internal::has_keyboard(const Window &window) const noexcept {
    return std::ranges::any_of(seats, [&](const auto &seat) { return seat->has_keyboard(window); });
}

bool Connection::supports(Protocol protocol) const noexcept {
    return !lost_ && internal_->managers[index(protocol)].version != 0;
}

std::uint32_t Connection::version(std::string_view interface) const noexcept {
    const auto found = std::ranges::find(globals_, interface, &Global::interface);
    return found == globals_.end() ? 0 : found->version;
}

void *Connection::bind_global(const wl_interface &interface, std::uint32_t newest) {
    const auto found = std::ranges::find(globals_, interface.name, &Global::interface);
    if (lost_ || found == globals_.end()) {
        return nullptr;
    }
    return wl_registry_bind(internal_->registry.get(), found->name, &interface,
                            std::min(found->version, newest));
}

const Monitor *Connection::monitor(std::string_view name) const noexcept {
    const auto found =
        std::ranges::find(monitors_, name, [](const auto &item) { return item->name; });
    return found == monitors_.end() ? nullptr : found->get();
}

const Monitor *Connection::monitor(const wl_output *output) const noexcept {
    const auto found =
        std::ranges::find(monitors_, output, [](const auto &item) { return item->output; });
    return found == monitors_.end() ? nullptr : found->get();
}

void Connection::report(Error problem) {
    internal_->problem(std::move(problem));
}

void Connection::after_sync(std::function<void()> callback) {
    if (lost_) {
        return;
    }
    auto sync = std::make_unique<Internal::Sync>(*internal_, std::move(callback),
                                                 Owned<wl_callback>(wl_display_sync(display_)));
    wl_callback_add_listener(sync->object.get(), &Internal::Events::sync, sync.get());
    internal_->syncs.push_back(std::move(sync));
}

} // namespace minnow::wayland
