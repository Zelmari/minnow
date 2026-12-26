#include "service/bluetooth.hpp"

#include "service/set_field.hpp"

#include <algorithm>
#include <array>
#include <tuple>

namespace minnow {

namespace {

constexpr const char *service_name = "org.bluez";
constexpr const char *adapter_interface = "org.bluez.Adapter1";
constexpr const char *device_interface = "org.bluez.Device1";
constexpr const char *battery_interface = "org.bluez.Battery1";
constexpr std::size_t max_adapters = 16;

// BlueZ describes problems in words for programmers.
BluetoothError explain(const BusError &error) {
    using enum BluetoothProblem;
    const auto &text = error.message;
    if (error.timed_out() || text.contains("page-timeout") || text.contains("Host is down") ||
        text.contains("abort-by-local")) {
        return {{"The device did not answer. Is it on and close?"}, no_answer};
    }
    if (error.name == "org.bluez.Error.NotReady") {
        return {{"Bluetooth is off"}, off};
    }
    if (error.name == "org.bluez.Error.InProgress" || text.contains("busy")) {
        return {{"Bluetooth is still busy with something else"}, busy};
    }
    if (error.name.ends_with(".Blocked") || text.contains("rfkill")) {
        return {{"Bluetooth is blocked by airplane mode or a switch"}, blocked};
    }
    return {{text, error.code},
            error.name == "org.bluez.Error.DoesNotExist" ? not_paired
            : error.denied()                             ? denied
            : error.unavailable()                        ? unavailable
                                                         : failed};
}

// Passes the answer of BlueZ on. Empty if nobody wants to hear it.
Bus::Done explained(Bluetooth::Done done) {
    if (!done) {
        return nullptr;
    }
    return [done = std::move(done)](const std::expected<void, BusError> &result) {
        done(result ? std::expected<void, BluetoothError>()
                    : std::unexpected(explain(result.error())));
    };
}

} // namespace

std::string_view to_string(BluetoothState state) noexcept {
    constexpr std::array<std::string_view, 4> names = {"disconnected", "connecting", "connected",
                                                       "disconnecting"};
    return names.at(static_cast<std::size_t>(state));
}

const Property Bluetooth::adapter_properties[] = {
    property<&Adapter::powered>("Powered"),
};
const Property Bluetooth::device_properties[] = {
    property<&Device::adapter>("Adapter"), property<&Device::address>("Address"),
    property<&Device::alias>("Alias"),     property<&Device::icon>("Icon"),
    property<&Device::paired>("Paired"),   property<&Device::connected>("Connected"),
};
const Property Bluetooth::battery_properties[] = {
    property<&Device::battery>("Percentage"),
};

bool Bluetooth::available() {
    read(available_field);
    return available_;
}

bool Bluetooth::powered() {
    read(powered_field);
    return powered_;
}

const std::vector<BluetoothDevice> &Bluetooth::devices() {
    read(devices_field);
    return list_;
}

void Bluetooth::start() {
    service_.emplace(bus_, service_name, false, [this](const std::string &owner) {
        clear();
        owner_ = owner;
        if (!owner.empty()) {
            objects_.emplace(
                bus_, owner, "/",
                [this](std::string_view path, std::string_view interface, Reader *properties,
                       bool all) { receive(path, interface, properties, all); },
                [this](bool) { update(); });
        }
        update();
    });
}

void Bluetooth::stop() noexcept {
    service_.reset();
    clear();
    update();
}

void Bluetooth::clear() noexcept {
    objects_.reset();
    adapters_.clear();
    devices_.clear();
    owner_.clear();
}

void Bluetooth::receive(std::string_view path, std::string_view interface, Reader *properties,
                        bool all) {
    const auto entry = [&](auto &map, std::size_t limit) {
        const auto found = map.find(path);
        return found == map.end() && properties && all && map.size() < limit
                   ? map.try_emplace(std::string(path)).first
                   : found;
    };
    if (interface == adapter_interface) {
        const auto adapter = entry(adapters_, max_adapters);
        if (adapter == adapters_.end()) {
            return;
        }
        if (properties) {
            read_properties(*properties, adapter_properties, &adapter->second, all);
        } else {
            adapters_.erase(adapter);
        }
    } else if (interface == device_interface || interface == battery_interface) {
        const auto device = entry(devices_, limits::list);
        if (device == devices_.end()) {
            return;
        }
        if (interface == battery_interface) {
            if (properties) {
                read_properties(*properties, battery_properties, &device->second, all);
            } else {
                device->second.battery.reset();
            }
        } else if (properties) {
            read_properties(*properties, device_properties, &device->second, all);
        } else {
            devices_.erase(device);
        }
    }
}

void Bluetooth::update() {
    // The first radio that is on, or else the first.
    auto chosen =
        std::ranges::find_if(adapters_, [](const auto &item) { return item.second.powered; });
    if (chosen == adapters_.end()) {
        chosen = adapters_.begin();
    }
    adapter_ = chosen == adapters_.end() ? std::string() : chosen->first;
    set_field(*this, available_field, available_, !adapter_.empty());
    set_field(*this, powered_field, powered_, !adapter_.empty() && chosen->second.powered);

    std::vector<BluetoothDevice> next;
    for (const auto &[path, device] : devices_) {
        // BlueZ also lists what it saw nearby.
        if (device.adapter != adapter_ || adapter_.empty() ||
            (!device.paired && !device.connected)) {
            continue;
        }
        const auto battery = device.battery.value_or(-1);
        next.push_back(
            {.id = device.address,
             .name = cut(device.alias.empty() ? device.address : device.alias, limits::name),
             .icon = cut(device.icon, limits::name),
             .state = device.busy.value_or(device.connected ? BluetoothState::connected
                                                            : BluetoothState::disconnected),
             .battery = battery >= 0 && battery <= 100 ? device.battery : std::nullopt});
    }
    std::ranges::sort(next, {}, [](const BluetoothDevice &device) {
        return std::tuple(device.state == BluetoothState::disconnected ||
                              device.state == BluetoothState::connecting,
                          std::string_view(device.name), std::string_view(device.id));
    });
    set_field(*this, devices_field, list_, std::move(next));
}

std::map<std::string, Bluetooth::Device, std::less<>>::iterator
Bluetooth::find(std::string_view id) {
    return std::ranges::find_if(devices_, [&](const auto &item) {
        return item.second.address == id && item.second.adapter == adapter_;
    });
}

void Bluetooth::fail(Done done, BluetoothError error) {
    bus_.loop().defer([done = std::move(done), error = std::move(error)] {
        if (done) {
            done(std::unexpected(error));
        }
    });
}

void Bluetooth::power(bool powered, Done done) {
    if (adapter_.empty()) {
        fail(std::move(done), {{"There is no Bluetooth"}, BluetoothProblem::unavailable});
        return;
    }
    bus_.run(set_property(bus_, {owner_, adapter_, adapter_interface}, "Powered")
                 .add("v", "b", powered ? 1 : 0),
             Bus::patient, explained(std::move(done)));
}

void Bluetooth::run(std::string_view id, const char *method, BluetoothState busy, Done done) {
    const auto found = find(id);
    if (found == devices_.end()) {
        fail(std::move(done), {{"This device is not paired"}, BluetoothProblem::not_paired});
        return;
    }
    // A newer request takes over. Its number tells whose answer this is.
    auto &device = found->second;
    device.busy = busy;
    const auto request = device.request = ++requests_;
    const std::weak_ptr<Bluetooth *> alive = self_;
    bus_.run(bus_.method(owner_, found->first, device_interface, method), connect_limit,
             [alive, request, path = found->first,
              done = explained(std::move(done))](const std::expected<void, BusError> &result) {
                 // The caller hears about it even if we are gone.
                 if (const auto self = alive.lock()) {
                     (*self)->finish(path, request);
                 }
                 if (done) {
                     done(result);
                 }
             });
    update();
}

void Bluetooth::finish(const std::string &path, unsigned request) {
    const auto device = devices_.find(path);
    if (device != devices_.end() && device->second.request == request) {
        device->second.busy.reset();
        update();
    }
}

void Bluetooth::connect(std::string_view id, Done done) {
    run(id, "Connect", BluetoothState::connecting, std::move(done));
}

void Bluetooth::disconnect(std::string_view id, Done done) {
    run(id, "Disconnect", BluetoothState::disconnecting, std::move(done));
}

void Bluetooth::forget(std::string_view id, Done done) {
    const auto found = find(id);
    if (found == devices_.end()) {
        fail(std::move(done), {{"This device is not paired"}, BluetoothProblem::not_paired});
        return;
    }
    bus_.run(bus_.method(owner_, adapter_, adapter_interface, "RemoveDevice")
                 .add("o", found->first.c_str()),
             Bus::patient, explained(std::move(done)));
}

} // namespace minnow
