#include "api/bluetooth.hpp"
#include "service/bluetooth.hpp"
#include "service/module.hpp"

namespace minnow {
namespace {

api::BluetoothProblem kind_of(const BluetoothError &error) {
    return static_cast<api::BluetoothProblem>(error.problem);
}

class DeviceItem final : public api::BluetoothDevice {
  public:
    DeviceItem(Bluetooth &bluetooth, minnow::BluetoothDevice first)
        : value(std::move(first)), bluetooth_(bluetooth) {}
    void set(const minnow::BluetoothDevice &next) {
        const auto old = std::exchange(value, next);
        const auto check = [&](Field field, auto member) {
            if (old.*member != value.*member) {
                changed(field);
            }
        };
        check(name_field, &minnow::BluetoothDevice::name);
        check(icon_field, &minnow::BluetoothDevice::icon);
        check(state_field, &minnow::BluetoothDevice::state);
        check(percent_field, &minnow::BluetoothDevice::battery);
    }

    std::string id() override { return value.id; }
    std::string name() override { return value.name; }
    std::string icon() override { return value.icon; }
    api::BluetoothState state() override { return static_cast<api::BluetoothState>(value.state); }
    std::optional<double> percent() override { return value.battery; }
    void connect(Hear<api::BluetoothProblem> on_done) override {
        bluetooth_.connect(value.id, report(std::move(on_done), kind_of));
    }
    void disconnect(Hear<api::BluetoothProblem> on_done) override {
        bluetooth_.disconnect(value.id, report(std::move(on_done), kind_of));
    }
    void forget(Hear<api::BluetoothProblem> on_done) override {
        bluetooth_.forget(value.id, report(std::move(on_done), kind_of));
    }

    minnow::BluetoothDevice value;

  private:
    Bluetooth &bluetooth_;
};

class BluetoothModule final : OnBus, public api::Bluetooth {
  public:
    explicit BluetoothModule(Loop &loop)
        : OnBus{Bus::shared(loop, Bus::Kind::system)}, bluetooth_(*bus),
          devices_([this]() -> const auto & { return bluetooth_.devices(); },
                   [this](const auto &value) {
                       return std::make_unique<DeviceItem>(bluetooth_, value);
                   }) {}

    bool available() override { return bluetooth_.available(); }
    bool enabled() override { return bluetooth_.powered(); }
    Result<void> set_enabled(bool value) override {
        bluetooth_.power(value, nullptr);
        return {};
    }
    std::vector<api::BluetoothDevice *> devices() override {
        return devices_.all<api::BluetoothDevice>();
    }

  protected:
    void start() override {}
    void stop() noexcept override {}

  private:
    minnow::Bluetooth bluetooth_;
    Objects<DeviceItem, minnow::BluetoothDevice> devices_;
};

} // namespace

std::unique_ptr<api::Bluetooth> api::Bluetooth::create(Loop &loop) {
    return std::make_unique<BluetoothModule>(loop);
}

} // namespace minnow
