#pragma once

#include "base/fd.hpp"
#include "base/loop.hpp"
#include "base/process.hpp"
#include "base/reactive.hpp"

#include <cstdint>
#include <functional>
#include <string>
#include <vector>

namespace minnow {

// Airplane mode: every Wi-Fi, Bluetooth and mobile radio is off. It comes from
// the kernel, so it also works without NetworkManager.
class Airplane final : public Service {
  public:
    struct Paths {
        std::string device = "/dev/rfkill";
        std::string command = "rfkill";
    };
    Airplane(Loop &loop, Commands &commands, Paths paths)
        : loop_(loop), commands_(commands), paths_(std::move(paths)) {}
    Airplane(Loop &loop, Commands &commands) : Airplane(loop, commands, Paths()) {}

    enum : Field { available_field, enabled_field };
    // Whether the computer has a radio.
    bool available();
    bool enabled();

    // Turns all radios off or on. The value changes when the kernel says so.
    void enable(bool enabled, std::function<void(Result<void>)> done);

  private:
    struct Radio {
        std::uint32_t id;
        bool blocked;
    };
    void start() override;
    void stop() noexcept override;
    void receive();
    void update();

    Loop &loop_;
    Commands &commands_;
    Paths paths_;
    Fd device_;
    Loop::Watch watch_;
    std::vector<Radio> radios_;
    bool available_ = false;
    bool enabled_ = false;
    std::vector<Process> running_;
};

} // namespace minnow
