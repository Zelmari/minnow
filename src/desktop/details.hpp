#pragma once

#include "desktop/compositor.hpp"
#include "desktop/desktop.hpp"

#include <functional>
#include <memory>
#include <vector>

namespace minnow::desktop {

// Adds what the compositor's own socket knows to the windows and workspaces.
class Details {
  public:
    // Calls back once if it is no use to try any longer.
    Details(Desktop &desktop, Loop &loop, Compositor::Address address,
            std::function<void()> gave_up);
    Details(const Details &) = delete;
    Details &operator=(const Details &) = delete;

    // Windows got identifiers, or the workspaces are different. Several calls
    // in the same turn of the loop cost no more than one.
    void changed() { join_.start({}); }
    // Compositors that do not report every move get asked.
    void window_moved();
    void move(const Window &window, const Workspace &workspace);

    // How long to wait before connecting again. Doubles each time.
    static constexpr std::chrono::milliseconds first_wait{250};
    static constexpr int most_attempts = 8;
    // Connections that last this long are fine.
    static constexpr std::chrono::minutes stable{1};
    // A move waits until the socket knows the window and the workspace, but
    // later than this it would be a surprise.
    static constexpr std::chrono::seconds most_patience{1};

  private:
    struct Move {
        WindowId window;
        WorkspaceId workspace;
        Loop::Clock::time_point until;
    };

    void connect();
    void ended(bool unusable);
    void join();
    void forget();
    const Compositor::Window *find(const Window &window) const noexcept;
    bool try_move(const Window &window, const Workspace &workspace);

    Desktop &desktop_;
    Loop &loop_;
    Compositor::Address address_;
    std::function<void()> gave_up_;
    Loop::Timer join_, retry_;
    std::unique_ptr<Compositor> compositor_;
    // It has told us everything at least once.
    bool complete_ = false;
    int attempts_ = 0;
    Loop::Clock::time_point connected_{};
    std::vector<Move> moves_;
};

} // namespace minnow::desktop
