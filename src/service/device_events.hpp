#pragma once

#include "base/fd.hpp"
#include "base/loop.hpp"

#include <functional>
#include <initializer_list>
#include <string_view>

namespace minnow {

// Tells when a device of some kind, such as "backlight", was added, removed or
// changed. It says no more than that: look at /sys to see how things are now.
// The kernel filters the messages, so other devices never wake Minnow up.
class DeviceEvents {
  public:
    DeviceEvents() noexcept = default;
    // Listens to what udev announces after its rules ran. The socket is for tests.
    static Result<DeviceEvents> listen(Loop &loop, std::initializer_list<std::string_view> kinds,
                                       std::function<void()> callback, Fd socket = Fd());

  private:
    Fd socket_;
    Loop::Watch watch_;
};

} // namespace minnow
