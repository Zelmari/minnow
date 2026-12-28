#pragma once

#include "wayland/connection.hpp"

#include <functional>
#include <memory>
#include <string>
#include <vector>

struct zwlr_output_power_v1;

namespace minnow::wayland {

// Turns all monitors off and on again. They stay a part of the desktop, so no window
// moves.
class MonitorPower {
  public:
    // problem: a monitor does not follow.
    MonitorPower(Connection &connection, std::function<void(const Error &)> problem);
    // Nobody else may know that they are off, so this turns them on.
    ~MonitorPower();
    MonitorPower(const MonitorPower &) = delete;
    MonitorPower &operator=(const MonitorPower &) = delete;

    // False sends the request in any case, because others can turn them off as well. It
    // fails only if they should go off and the compositor has no way to do that.
    Result<void> set_asleep(bool asleep);
    bool asleep() const noexcept { return asleep_; }

  private:
    struct Events;
    struct Control;
    void add(const Monitor &monitor);
    void monitor_added(const Monitor &monitor);

    Connection &connection_;
    std::function<void(const Error &)> problem_;
    bool asleep_ = false;
    std::vector<std::unique_ptr<Control>> controls_; // only while they are off
    std::vector<std::string> returned_;
    Signal<const Monitor &>::Listener added_, removed_;
};

} // namespace minnow::wayland
