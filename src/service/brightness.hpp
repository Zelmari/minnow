#pragma once

#include "base/reactive.hpp"
#include "service/bus.hpp"
#include "service/device_events.hpp"

#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <sys/types.h>
#include <utility>
#include <vector>

namespace minnow {

// The light of a built-in monitor or of a keyboard.
struct Light {
    // As in /sys, such as "intel_backlight" or "tpacpi::kbd_backlight".
    std::string name;
    bool keyboard = false;
    // The connector of its monitor, such as "eDP-1", if the driver tells.
    std::string monitor{};
    int percent = 0;
    bool operator==(const Light &) const = default;
};

// The brightness of built-in monitors and keyboards. External monitors are not
// here, because they do not tell anyone when they change.
class Brightness final : public Service {
  public:
    // The folder and the socket are for tests.
    Brightness(Loop &loop, Bus &system, std::string sys = "/sys", Fd events = Fd());

    enum : Field { lights_field, monitor_field, keyboard_field };
    // Monitors before keyboards, the best way to control a monitor first.
    const std::vector<Light> &lights();
    // Of the first monitor and the first keyboard. Empty if there is none.
    std::optional<int> monitor();
    std::optional<int> keyboard();

    // Shows the new value at once and returns to the real one if it fails. An
    // empty name means the first monitor or keyboard. 0 is the lowest light a
    // monitor can have, never dark, but it turns a keyboard light off. This also
    // works when nobody reads.
    Result<void> set_monitor(double percent, std::string_view name = {});
    Result<void> set_keyboard(double percent, std::string_view name = {});
    // Adds to the brightness, and moves at least one step. Some keyboards have
    // only three.
    Result<void> change_monitor(double percent, std::string_view name = {});
    Result<void> change_keyboard(double percent, std::string_view name = {});

    // Hears when a change was refused.
    std::function<void(const Error &)> on_problem;

  private:
    struct Device {
        std::string folder;
        std::string kind; // "backlight" or "leds"
        std::string name;
        std::string monitor;
        // Of its folder, to notice another light with the same name.
        std::pair<dev_t, ino_t> number;
        std::uint32_t most = 0;
        std::uint32_t value = 0;
        int rank = 0;
        // The newest value that is still to be set.
        std::optional<std::uint32_t> wanted;
        Bus::Handle call;
        // Keyboards with their own keys for it tell about changes here.
        Fd changed;
        Loop::Watch watch;

        bool keyboard() const noexcept { return kind == "leds"; }
        bool busy() const noexcept { return wanted || call; }
        int percent() const noexcept;
        std::uint32_t steps(double percent) const noexcept;
    };

    void start() override;
    void stop() noexcept override;
    void scan();
    void add_devices(const char *kind, std::vector<Device> &found);
    void watch_keys(Device &device);
    void read_values();
    void show();
    Result<void> set(bool keyboard, std::string_view name, double percent, bool relative);
    void send(Device &device);
    void finished(const std::string &name, const Result<void> &result);

    Loop &loop_;
    Bus &bus_;
    std::string sys_;
    Fd test_events_;
    DeviceEvents events_;
    std::vector<Device> devices_;
    std::vector<Light> lights_;
    std::optional<int> monitor_;
    std::optional<int> keyboard_;
    // Keeps the service running until a change is done.
    Hold hold_;
};

} // namespace minnow
