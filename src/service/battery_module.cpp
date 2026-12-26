#include "api/battery.hpp"
#include "service/battery.hpp"
#include "service/module.hpp"

namespace minnow {
namespace {

std::optional<double> number(std::optional<int> value) {
    return value ? std::optional<double>(*value) : std::nullopt;
}
api::BatteryState convert(ChargeState state) {
    return static_cast<api::BatteryState>(state);
}

class DeviceItem final : public api::BatteryDevice {
  public:
    explicit DeviceItem(minnow::BatteryDevice first) : value(std::move(first)) {}
    void set(const minnow::BatteryDevice &next) {
        const auto old = std::exchange(value, next);
        const auto check = [&](Field field, auto member) {
            if (old.*member != value.*member) {
                changed(field);
            }
        };
        check(name_field, &minnow::BatteryDevice::name);
        check(kind_field, &minnow::BatteryDevice::kind);
        check(percent_field, &minnow::BatteryDevice::percent);
        check(state_field, &minnow::BatteryDevice::state);
        check(health_field, &minnow::BatteryDevice::health);
        check(internal_field, &minnow::BatteryDevice::internal);
    }

    std::string id() override { return value.id; }
    std::string name() override { return value.name; }
    std::string kind() override { return std::string(value.kind); }
    std::optional<double> percent() override { return number(value.percent); }
    api::BatteryState state() override { return convert(value.state); }
    std::optional<double> health() override { return number(value.health); }
    bool internal() override { return value.internal; }

    minnow::BatteryDevice value;
};

class BatteryModule final : OnBus, public api::Battery {
  public:
    explicit BatteryModule(Loop &loop)
        : OnBus{Bus::shared(loop, Bus::Kind::system)}, battery_(*bus), list_(*bus),
          devices_([this]() -> const auto & { return list_.devices(); },
                   [](const auto &value) { return std::make_unique<DeviceItem>(value); }) {}

    bool available() override { return battery_.available(); }
    std::optional<double> percent() override { return number(battery_.percent()); }
    api::BatteryState state() override { return convert(battery_.state()); }
    std::optional<double> time_left() override { return number(battery_.time_left()); }
    std::optional<double> power() override { return battery_.power(); }
    api::BatteryWarning warning() override {
        return static_cast<api::BatteryWarning>(battery_.warning());
    }
    bool plugged_in() override { return battery_.plugged_in(); }
    std::vector<api::BatteryDevice *> devices() override {
        return devices_.all<api::BatteryDevice>();
    }

  protected:
    void start() override {}
    void stop() noexcept override {}

  private:
    minnow::Battery battery_;
    BatteryDevices list_;
    Objects<DeviceItem, minnow::BatteryDevice> devices_;
};

} // namespace

std::unique_ptr<api::Battery> api::Battery::create(Loop &loop) {
    return std::make_unique<BatteryModule>(loop);
}

} // namespace minnow
