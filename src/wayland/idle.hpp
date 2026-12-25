#pragma once

#include "wayland/connection.hpp"

#include <chrono>
#include <functional>
#include <memory>

struct ext_idle_notification_v1;

namespace minnow::wayland {

// Tells when nobody has used the computer for a while. The compositor keeps the
// time, so this costs no wakeups.
class IdleWatch {
  public:
    struct Options {
        std::chrono::milliseconds after{};
        // Counts as idle even if a video player or another program asks to keep
        // the screen on. Compositors that cannot do this respect such programs.
        bool ignore_inhibitors = false;
    };

    // changed(true) runs when the time is over, changed(false) at the next input.
    static Result<std::unique_ptr<IdleWatch>> create(Connection &connection, Options options,
                                                     std::function<void(bool idle)> changed);
    ~IdleWatch();
    bool idle() const noexcept { return idle_; }

  private:
    struct Events;
    explicit IdleWatch(std::function<void(bool)> changed) : changed_(std::move(changed)) {}
    Owned<ext_idle_notification_v1> notification_;
    std::function<void(bool)> changed_;
    bool idle_ = false;
};

} // namespace minnow::wayland
