#pragma once

#include "wayland/clipboard.hpp"
#include "wayland/connection.hpp"
#include "wayland/protocols.hpp"
#include "wayland/window.hpp"

#include <array>
#include <deque>
#include <functional>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

// Shared by the source files of this part.
namespace minnow::wayland {

// The most a window side can have. Buffers beyond this do not fit the protocol.
inline constexpr int side_limit = 16384;

// Cuts text to a number of bytes, without splitting a character.
std::string cut(std::string_view text, std::size_t bytes);

struct Connection::Internal {
    explicit Internal(Connection &connection);
    ~Internal();

    // Null if the compositor does not have it. Bound by its first user.
    template <typename T> T *manager() {
        return reinterpret_cast<T *>(manager(ProtocolOf<T>::value));
    }
    wl_proxy *manager(Protocol protocol);
    std::uint32_t manager_version(Protocol protocol) const noexcept;
    // "... needs X, which this compositor does not have".
    std::unexpected<Error> missing(std::string_view what, Protocol protocol) const;

    Seat *seat(std::uint32_t name) const noexcept;
    void problem(Error error);
    // The end of the connection waits until the compositor has read everything. It
    // drops what it has not read by the time a program is gone.
    void last_words_matter() noexcept { wait_at_end = true; }

    void window_shown(Window &window);
    void window_hidden(Window &window) noexcept;
    // Runs Window::update() before the loop sleeps.
    void schedule(Window &window);
    // Tells the owner that the window is gone, before the loop sleeps.
    void tell_closed(Window &window);
    // Looks which windows want keys, before the loop sleeps.
    void keyboards_changed();
    // Whether the compositor sends keys to it or to one of its popups.
    bool has_keyboard(const Window &window) const noexcept;

    // The rest is for connection.cpp.
    struct Events;
    struct Output;
    struct Manager {
        wl_proxy *proxy = nullptr;
        std::uint32_t name = 0, version = 0;
        bool former = false; // under its former name
    };
    struct Sync {
        Internal &internal;
        std::function<void()> callback;
        Owned<wl_callback> object;
    };

    Result<void> start();
    void readable(std::uint32_t events);
    void prepare();
    void flush();
    void lose();
    void wait_for_compositor() const;
    void deliver_closed();
    void deliver();
    void update_keyboards();
    void add_global(const Global &global);
    void remove_global(std::uint32_t name);

    Connection &connection;
    Owned<wl_registry> registry;
    Owned<wl_compositor> compositor;
    Owned<wl_shm> shm;
    std::array<Manager, protocol_count> managers;
    std::vector<std::unique_ptr<Output>> outputs;
    std::vector<std::unique_ptr<Seat>> seats;
    std::vector<std::unique_ptr<Clipboard::Device>> clipboards;
    std::vector<std::unique_ptr<Clipboard::Paste>> pastes;
    std::deque<std::unique_ptr<Sync>> syncs; // answered in this order
    std::vector<Window *> windows;           // visible ones
    // Nobody is told anything from inside a call to this part, because the owner
    // may do anything in reply. It waits here until the loop is about to sleep.
    std::vector<Window *> scheduled, closed;
    std::vector<Error> problems;
    bool keyboards_outdated = false;
    Loop::Watch watch;
    Loop::Hook hook;
    bool writing_blocked = false;
    bool wait_at_end = false;
};

// The window a surface belongs to. Null for surfaces that are not windows, and
// for those that were destroyed while the event was on its way.
Window *window_of(wl_surface *surface) noexcept;

} // namespace minnow::wayland
