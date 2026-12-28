#include "service/battery.hpp"

#include "base/files.hpp"
#include "base/short_text.hpp"
#include "service/set_field.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <filesystem>

namespace minnow {

namespace {

constexpr const char *upower_name = "org.freedesktop.UPower";
constexpr const char *upower_path = "/org/freedesktop/UPower";
constexpr const char *upower_interface = "org.freedesktop.UPower";
constexpr const char *device_interface = "org.freedesktop.UPower.Device";
constexpr const char *total_path = "/org/freedesktop/UPower/devices/DisplayDevice";
constexpr std::size_t max_devices = 32;

constexpr std::uint32_t line_power = 1;
constexpr std::uint32_t battery = 2;
constexpr std::uint32_t ups = 3;

// In the order of UPower's numbers.
constexpr std::array<ShortText<14>, 29> kinds = {
    "unknown",  "line_power", "battery",  "ups",          "monitor",        "mouse",
    "keyboard", "pda",        "phone",    "media_player", "tablet",         "computer",
    "gamepad",  "pen",        "touchpad", "modem",        "network",        "headset",
    "speakers", "headphones", "video",    "audio",        "remote_control", "printer",
    "scanner",  "camera",     "wearable", "toy",          "bluetooth"};

constexpr Property raw_properties[] = {
    property<&Battery::Raw::type>("Type"),
    property<&Battery::Raw::present>("IsPresent"),
    property<&Battery::Raw::percent>("Percentage"),
    property<&Battery::Raw::state>("State"),
    property<&Battery::Raw::time_to_empty>("TimeToEmpty"),
    property<&Battery::Raw::time_to_full>("TimeToFull"),
    property<&Battery::Raw::rate>("EnergyRate"),
    property<&Battery::Raw::warning>("WarningLevel"),
    property<&Battery::Raw::capacity>("Capacity"),
    property<&Battery::Raw::model>("Model"),
    property<&Battery::Raw::power_supply>("PowerSupply"),
};

ChargeState charge_state(std::uint32_t state) {
    switch (state) {
    case 1:
        return ChargeState::charging;
    case 2:
        return ChargeState::discharging;
    case 3:
        return ChargeState::empty;
    case 4:
        return ChargeState::full;
    case 5:
    case 6:
        return ChargeState::pending;
    default:
        return ChargeState::unknown;
    }
}

BatteryWarning warning_level(std::uint32_t level) {
    switch (level) {
    case 3:
        return BatteryWarning::low;
    case 4:
        return BatteryWarning::critical;
    case 5:
        return BatteryWarning::action;
    default:
        return BatteryWarning::none;
    }
}

std::optional<int> percentage(double value) {
    if (value < 0 || value > 1000) {
        return std::nullopt;
    }
    return static_cast<int>(std::lround(std::min(value, 100.0)));
}

std::optional<int> minutes(std::int64_t seconds) {
    // UPower says 0 when it does not know. Two weeks is as good as unknown.
    if (seconds <= 0 || seconds > std::int64_t{14} * 24 * 3600) {
        return std::nullopt;
    }
    return static_cast<int>(std::max<std::int64_t>(seconds / 60, 1) * 60);
}

// UPower only runs when a program asks for it. Without a battery there is no
// reason to do that.
bool kernel_has_battery(const std::string &folder) {
    std::error_code error;
    const std::filesystem::directory_iterator end;
    for (std::filesystem::directory_iterator entry(folder, error); !error && entry != end;
         entry.increment(error)) {
        const auto type = read_file(entry->path() / "type");
        if (type && type->starts_with("Battery")) {
            return true;
        }
    }
    return false;
}

} // namespace

std::string_view to_string(ChargeState state) noexcept {
    constexpr std::array<std::string_view, 6> names = {"unknown", "charging", "discharging",
                                                       "empty",   "full",     "pending"};
    return names.at(static_cast<std::size_t>(state));
}

std::string_view to_string(BatteryWarning warning) noexcept {
    constexpr std::array<std::string_view, 4> names = {"none", "low", "critical", "action"};
    return names.at(static_cast<std::size_t>(warning));
}

const Property Battery::Daemon::properties[] = {property<&Daemon::on_battery>("OnBattery")};

bool Battery::available() {
    read(available_field);
    return values_.available;
}

std::optional<int> Battery::percent() {
    read(percent_field);
    return values_.percent;
}

ChargeState Battery::state() {
    read(state_field);
    return values_.state;
}

std::optional<int> Battery::time_left() {
    read(time_left_field);
    return values_.time_left;
}

std::optional<double> Battery::power() {
    read(power_field);
    return values_.power;
}

BatteryWarning Battery::warning() {
    read(warning_field);
    return values_.warning;
}

bool Battery::plugged_in() {
    read(plugged_in_field);
    return values_.plugged_in;
}

void Battery::start() {
    const bool wanted = kernel_has_battery(supplies_);
    service_.emplace(bus_, upower_name, wanted, [this](const std::string &owner) {
        total_.reset();
        source_.reset();
        raw_ = {};
        daemon_ = {};
        if (!owner.empty()) {
            total_.emplace(bus_, Mirror::Target{owner, total_path, device_interface},
                           raw_properties, &raw_, [this] { update(); });
            source_.emplace(bus_, Mirror::Target{owner, upower_path, upower_interface},
                            Daemon::properties, &daemon_, [this] { update(); });
        }
        update();
    });
}

void Battery::stop() noexcept {
    service_.reset();
    total_.reset();
    source_.reset();
    show({});
}

void Battery::update() {
    // With only one of them, a battery in use would look plugged in for a moment.
    const auto waiting = [](const std::optional<Mirror> &mirror) {
        return mirror && !mirror->loaded() && !mirror->error();
    };
    if (waiting(total_) || waiting(source_)) {
        return;
    }
    Values next;
    next.plugged_in = !daemon_.on_battery;
    if (raw_.present && (raw_.type == battery || raw_.type == ups)) {
        next.available = true;
        next.percent = percentage(raw_.percent);
        next.state = charge_state(raw_.state);
        next.warning = warning_level(raw_.warning);
        if (next.state == ChargeState::charging) {
            next.time_left = minutes(raw_.time_to_full);
        } else if (next.state == ChargeState::discharging) {
            next.time_left = minutes(raw_.time_to_empty);
        }
        // Some drivers report a negative number while discharging.
        if (const double rate = std::abs(raw_.rate); rate < 10000) {
            next.power = std::round(rate * 10) / 10;
        }
    }
    show(next);
}

void Battery::show(Values next) {
    set_field(*this, available_field, values_.available, next.available);
    set_field(*this, percent_field, values_.percent, next.percent);
    set_field(*this, state_field, values_.state, next.state);
    set_field(*this, time_left_field, values_.time_left, next.time_left);
    set_field(*this, power_field, values_.power, next.power);
    set_field(*this, warning_field, values_.warning, next.warning);
    set_field(*this, plugged_in_field, values_.plugged_in, next.plugged_in);
}

const std::vector<BatteryDevice> &BatteryDevices::devices() {
    read(devices_field);
    return list_;
}

void BatteryDevices::start() {
    const bool wanted = kernel_has_battery(supplies_);
    service_.emplace(bus_, upower_name, wanted, [this](const std::string &owner) {
        clear();
        if (!owner.empty()) {
            signals_ =
                bus_.match({.sender = owner, .path = upower_path, .interface = upower_interface},
                           [this](const Message &signal) {
                               std::string_view path;
                               if (!signal.read().read(path)) {
                                   return;
                               }
                               if (signal.member() == "DeviceAdded") {
                                   add(path);
                               } else if (signal.member() == "DeviceRemoved") {
                                   remove(path);
                               }
                           });
            question_ =
                bus_.call(bus_.method(owner, upower_path, upower_interface, "EnumerateDevices"),
                          Bus::patient, [this](const Bus::Reply &reply) {
                              std::vector<std::string> paths;
                              if (reply) {
                                  reply->read().read(paths);
                              }
                              for (const auto &path : paths) {
                                  add(path);
                              }
                          });
        }
        update();
    });
}

void BatteryDevices::stop() noexcept {
    service_.reset();
    clear();
    update();
}

void BatteryDevices::clear() noexcept {
    signals_.reset();
    question_.reset();
    devices_.clear();
}

void BatteryDevices::add(std::string_view path) {
    if (devices_.size() >= max_devices || std::ranges::contains(devices_, path, &Device::path)) {
        return;
    }
    auto &device = *devices_.emplace_back(std::make_unique<Device>());
    device.path = path;
    device.mirror.emplace(bus_, Mirror::Target{service_->owner(), device.path, device_interface},
                          raw_properties, &device.raw, [this] { update(); });
}

void BatteryDevices::remove(std::string_view path) {
    std::erase_if(devices_, [&](const auto &device) { return device->path == path; });
    update();
}

void BatteryDevices::update() {
    std::vector<BatteryDevice> next;
    for (const auto &device : devices_) {
        const auto &raw = device->raw;
        if (!device->mirror->loaded() || !raw.present || raw.type == line_power) {
            continue;
        }
        const auto slash = device->path.rfind('/');
        auto &shown = next.emplace_back();
        shown.id = device->path.substr(slash + 1);
        shown.name = cut(raw.model, limits::name);
        shown.kind = raw.type < kinds.size() ? std::string_view(kinds[raw.type]) : "unknown";
        shown.percent = percentage(raw.percent);
        shown.state = charge_state(raw.state);
        shown.health = raw.capacity > 0 ? percentage(raw.capacity) : std::nullopt;
        shown.internal = raw.power_supply;
    }
    // The bus lists them in no particular order.
    std::ranges::sort(next, {}, &BatteryDevice::id);
    set_field(*this, devices_field, list_, std::move(next));
}

} // namespace minnow
