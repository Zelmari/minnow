#pragma once

#include "base/reactive.hpp"
#include "service/bus_properties.hpp"

#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace minnow {

enum class ChargeState : std::uint8_t { unknown, charging, discharging, empty, full, pending };
enum class BatteryWarning : std::uint8_t { none, low, critical, action };
std::string_view to_string(ChargeState state) noexcept;
std::string_view to_string(BatteryWarning warning) noexcept;

// Where the kernel lists batteries and chargers.
constexpr const char *kernel_supplies = "/sys/class/power_supply";

// The charge of this computer, from UPower. All its batteries count as one.
// Values that nobody knows are empty. They are rounded, so that a change too
// small to show causes no work.
//
// UPower is started if the kernel knows a battery. On other computers it is only
// used if it runs anyway.
class Battery final : public Service {
  public:
    explicit Battery(Bus &system, std::string supplies = kernel_supplies)
        : bus_(system), supplies_(std::move(supplies)) {}

    enum : Field {
        available_field,
        percent_field,
        state_field,
        time_left_field,
        power_field,
        warning_field,
        plugged_in_field
    };
    // Whether there is a battery.
    bool available();
    std::optional<int> percent();
    ChargeState state();
    // Seconds until full or empty, in whole minutes.
    std::optional<int> time_left();
    // Watts going in or out, with one decimal.
    std::optional<double> power();
    BatteryWarning warning();
    // Also true for a computer without a battery.
    bool plugged_in();

    struct Raw {
        std::uint32_t type = 0;
        bool present = false;
        double percent = -1;
        std::uint32_t state = 0;
        std::int64_t time_to_empty = 0;
        std::int64_t time_to_full = 0;
        double rate = 0;
        std::uint32_t warning = 0;
        double capacity = 0;
        std::string model;
        bool power_supply = false;
    };

  private:
    struct Values {
        bool available = false;
        std::optional<int> percent;
        ChargeState state = ChargeState::unknown;
        std::optional<int> time_left;
        std::optional<double> power;
        BatteryWarning warning = BatteryWarning::none;
        bool plugged_in = true;
    };
    struct Daemon {
        bool on_battery = false;
        static const Property properties[];
    };

    void start() override;
    void stop() noexcept override;
    void update();
    void show(Values next);

    Bus &bus_;
    std::string supplies_;
    Values values_;
    Raw raw_;
    Daemon daemon_;
    std::optional<NameWatch> service_;
    std::optional<Mirror> total_;
    std::optional<Mirror> source_;
};

struct BatteryDevice {
    // Stays the same while the device is there.
    std::string id;
    std::string name;
    // "battery", "mouse", "keyboard", "headset", "phone" and so on, or "unknown".
    std::string_view kind;
    std::optional<int> percent;
    ChargeState state = ChargeState::unknown;
    // What is left of its original capacity, in percent.
    std::optional<int> health;
    // Powers this computer.
    bool internal = false;
    bool operator==(const BatteryDevice &) const = default;
};

// Every battery and every device with one, such as a mouse or headset.
class BatteryDevices final : public Service {
  public:
    explicit BatteryDevices(Bus &system, std::string supplies = kernel_supplies)
        : bus_(system), supplies_(std::move(supplies)) {}

    enum : Field { devices_field };
    const std::vector<BatteryDevice> &devices();

  private:
    struct Device {
        std::string path;
        Battery::Raw raw;
        std::optional<Mirror> mirror;
    };

    void start() override;
    void stop() noexcept override;
    void clear() noexcept;
    void add(std::string_view path);
    void remove(std::string_view path);
    void update();

    Bus &bus_;
    std::string supplies_;
    std::vector<BatteryDevice> list_;
    std::vector<std::unique_ptr<Device>> devices_;
    std::optional<NameWatch> service_;
    Bus::Handle signals_;
    Bus::Handle question_;
};

} // namespace minnow
