#pragma once

#include "wayland/window.hpp"

#include <functional>
#include <memory>
#include <string>
#include <vector>

struct ext_session_lock_surface_v1;
struct ext_session_lock_v1;

namespace minnow::wayland {

// Locks the session. While it is locked, the compositor shows only LockWindows
// and sends all input to them.
//
// If this program ends or crashes without unlock(), the session stays locked.
class SessionLock {
  public:
    struct Callbacks {
        // The normal desktop is no longer visible. Only now is it safe to suspend.
        std::function<void()> locked;
        // The compositor refused, usually because another lock screen is running,
        // or it ended the lock by itself. All lock windows are hidden.
        std::function<void()> finished;
    };

    // Create a LockWindow for each monitor right away. The compositor may wait
    // for them before it reports the session as locked.
    static Result<std::unique_ptr<SessionLock>> request(Connection &connection,
                                                        Callbacks callbacks);
    ~SessionLock();
    SessionLock(const SessionLock &) = delete;
    SessionLock &operator=(const SessionLock &) = delete;

    bool locked() const noexcept { return state_ == State::locked; }
    // Ends the lock and closes its windows. Exit only after done() has run:
    // before that the compositor may not have heard of it. Before locked() this
    // waits for the compositor's decision first, and locked() no longer runs.
    void unlock(std::function<void()> done);

  private:
    enum class State : std::uint8_t { requested, unlocking, locked, over };
    struct Events;
    friend class LockWindow;
    SessionLock(Connection &connection, Callbacks callbacks);
    void release() noexcept;
    void unlocked();

    Connection &connection_;
    Callbacks callbacks_;
    std::function<void()> unlocked_;
    ext_session_lock_v1 *lock_ = nullptr;
    State state_ = State::requested;
    std::vector<class LockWindow *> windows_;
};

// Covers one monitor while the session is locked. Its size is always the one the
// compositor gives. It cannot have popups, so draw menus inside of it.
class LockWindow final : public Window {
  public:
    // Destroy it before the lock.
    LockWindow(SessionLock &lock, std::string monitor, WindowOwner &owner);
    ~LockWindow() override;

  private:
    struct Events;
    Result<void> create_role() override;
    void destroy_role() noexcept override;
    void acknowledge(std::uint32_t serial) override;
    bool wants_keyboard() const noexcept override { return true; }
    // Without a text field, because an input method should not see passwords.
    bool composes() const noexcept override { return true; }
    // The protocol has no way to put a popup on one, and forbids asking first.
    bool can_have_popups() const noexcept override { return false; }
    bool asks_first() const noexcept override { return false; }

    SessionLock &lock_;
    std::string monitor_;
    Owned<ext_session_lock_surface_v1> role_;
};

} // namespace minnow::wayland
