#pragma once

#include "base/loop.hpp"
#include "lock/look.hpp"
#include "lock/unlocker.hpp"
#include "paint/raster.hpp"
#include "shell/scene.hpp"
#include "text/text.hpp"
#include "ui/tree.hpp"
#include "wayland/connection.hpp"
#include "wayland/session_lock.hpp"

#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace minnow::lock {

// Locks the session and covers every monitor until the password was right.
class Screen {
  public:
    enum class End : std::uint8_t {
        unlocked,
        refused, // the compositor did not lock the session, or no longer does
        lost,    // the connection ended. The session may still be locked.
    };
    struct Options {
        std::string auth_program{};
        image::CacheOptions images{};
        // Makes the look, once the session is about to be locked. Null, or a null
        // result, means the built-in one.
        std::function<std::unique_ptr<Look>(shell::Toolkit &toolkit)> look{};
        std::function<void()> asked{};  // the compositor may lock the session now
        std::function<void()> locked{}; // the desktop can no longer be seen
        std::function<void(End end)> ended{};
        std::function<void(const Error &error)> problem{};
        Patience patience{};
    };

    // Locks once the connection is ready. Do not use the connection for anything
    // else.
    Screen(wayland::Connection &connection, Options options);
    ~Screen();
    Screen(const Screen &) = delete;
    Screen &operator=(const Screen &) = delete;

    // Goes back to the built-in look, for example because a config is broken. May
    // be called from inside of the look.
    void use_built_in_look();
    // Unlocks without a password. Not before asked() has run.
    void unlock();

  private:
    class Monitor;
    void lock();
    void add_monitor(const wayland::Monitor &monitor);
    void show_status();
    void replace_look();
    void end(End end);
    void report(const Error &error) const;
    void check_hidden();
    void tell_locked();
    void watch_focus();
    void regain_focus();

    Loop &loop_;
    Options options_;
    wayland::Connection &connection_;
    std::unique_ptr<text::Engine> text_; // null if there are no fonts
    std::unique_ptr<shell::Toolkit> toolkit_;
    paint::Raster raster_;
    std::unique_ptr<Look> look_; // null without fonts
    std::unique_ptr<wayland::SessionLock> lock_;
    std::vector<std::unique_ptr<Monitor>> monitors_;
    Unlocker unlocker_;
    Loop::Timer quiet_, replace_, unfocused_, hidden_;
    std::size_t focus_tries_ = 0;
    bool waiting_ = false; // for the keyboard
    bool told_ = false;    // that the desktop is hidden
    bool plain_ = false;   // it has the built-in look
    bool unlocking_ = false;
    bool ended_ = false;
    std::vector<std::shared_ptr<void>> listeners_;
};

} // namespace minnow::lock
