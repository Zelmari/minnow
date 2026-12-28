#include "wayland/session_lock.hpp"

#include "wayland/internal.hpp"

#include <algorithm>

namespace minnow::wayland {

struct SessionLock::Events {
    static void locked(SessionLock &self) {
        if (std::exchange(self.state_, State::locked) == State::unlocking) {
            return self.unlocked();
        }
        if (self.callbacks_.locked) {
            self.callbacks_.locked();
        }
    }
    static void finished(SessionLock &self) {
        if (self.state_ == State::unlocking) {
            return self.unlocked();
        }
        self.release();
        // The callback may destroy the lock.
        if (const auto callback = std::move(self.callbacks_.finished)) {
            callback();
        }
    }

    static constexpr ext_session_lock_v1_listener lock{
        .locked = Callback<locked>::call,
        .finished = Callback<finished>::call,
    };
};

SessionLock::SessionLock(Connection &connection, Callbacks callbacks)
    : connection_(connection), callbacks_(std::move(callbacks)) {}

Result<std::unique_ptr<SessionLock>> SessionLock::request(Connection &connection,
                                                          Callbacks callbacks) {
    auto &internal = connection.internal();
    auto *manager = internal.manager<ext_session_lock_manager_v1>();
    if (manager == nullptr) {
        return internal.missing("The lock screen", Protocol::session_lock);
    }
    std::unique_ptr<SessionLock> result(new SessionLock(connection, std::move(callbacks)));
    result->lock_ = ext_session_lock_manager_v1_lock(manager);
    ext_session_lock_v1_add_listener(result->lock_, &Events::lock, result.get());
    // Now, because what the caller does next may take a while, and until the
    // compositor hears of this everybody can see the desktop.
    wl_display_flush(connection.display());
    return result;
}

SessionLock::~SessionLock() {
    if (state_ != State::locked) {
        release();
    } else if (lock_ != nullptr) {
        // Forgets the lock without a word to the compositor, which keeps the
        // session locked.
        wl_proxy_destroy(reinterpret_cast<wl_proxy *>(lock_));
    }
}

void SessionLock::release() noexcept {
    if (lock_ != nullptr) {
        if (state_ == State::locked) {
            ext_session_lock_v1_unlock_and_destroy(lock_);
        } else {
            ext_session_lock_v1_destroy(lock_);
        }
        lock_ = nullptr;
    }
    state_ = State::over;
    // The other way around the compositor would show an empty screen in between.
    for (auto *window : windows_) {
        window->hide();
    }
}

void SessionLock::unlock(std::function<void()> done) {
    unlocked_ = std::move(done);
    if (state_ == State::requested || state_ == State::unlocking) {
        // The compositor may have locked the session already without us knowing.
        // Taking the request back would then be an error, and the session would
        // stay locked.
        state_ = State::unlocking;
    } else {
        unlocked();
    }
}

void SessionLock::unlocked() {
    release();
    connection_.after_sync(std::move(unlocked_));
}

struct LockWindow::Events {
    static void configure(LockWindow &self, std::uint32_t serial, std::uint32_t width,
                          std::uint32_t height) {
        const auto side = [](std::uint32_t given) {
            return static_cast<int>(std::min(given, std::uint32_t{side_limit}));
        };
        self.Window::configure({side(width), side(height)}, serial);
    }
    static constexpr ext_session_lock_surface_v1_listener surface{.configure =
                                                                      Callback<configure>::call};
};

LockWindow::LockWindow(SessionLock &lock, std::string monitor, WindowOwner &owner)
    : Window(lock.connection_, owner), lock_(lock), monitor_(std::move(monitor)) {
    lock.windows_.push_back(this);
}

LockWindow::~LockWindow() {
    hide();
    std::erase(lock_.windows_, this);
}

Result<void> LockWindow::create_role() {
    const auto *monitor = connection().monitor(monitor_);
    if (monitor == nullptr) {
        return failure("There is no monitor called " + monitor_);
    }
    if (lock_.lock_ == nullptr) {
        return failure("The session is no longer locked");
    }
    stay_on(*monitor);
    role_.reset(ext_session_lock_v1_get_lock_surface(lock_.lock_, surface(), monitor->output));
    ext_session_lock_surface_v1_add_listener(role_.get(), &Events::surface, this);
    return {};
}

void LockWindow::destroy_role() noexcept {
    role_.reset();
}

void LockWindow::acknowledge(std::uint32_t serial) {
    ext_session_lock_surface_v1_ack_configure(role_.get(), serial);
}

} // namespace minnow::wayland
