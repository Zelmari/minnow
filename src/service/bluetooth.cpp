#include "service/bluetooth.hpp"

#include "base/utf8.hpp"
#include "service/set_field.hpp"

#include <algorithm>
#include <array>
#include <tuple>

namespace minnow {

using namespace std::chrono_literals;

namespace {

constexpr const char *service_name = "org.bluez";
constexpr const char *adapter_interface = "org.bluez.Adapter1";
constexpr const char *device_interface = "org.bluez.Device1";
constexpr const char *battery_interface = "org.bluez.Battery1";
constexpr const char *already_paired = "org.bluez.Error.AlreadyExists";
constexpr std::size_t max_adapters = 16;

// BlueZ describes problems in words for programmers.
BluetoothError explain(const BusError &error) {
    using enum BluetoothProblem;
    const auto &text = error.message;
    if (error.timed_out() || text.contains("page-timeout") || text.contains("Host is down") ||
        text.contains("abort-by-local") ||
        error.name == "org.bluez.Error.ConnectionAttemptFailed" ||
        error.name == "org.bluez.Error.AuthenticationTimeout") {
        return {{"The device did not answer. Is it on and close?"}, no_answer};
    }
    if (error.name == "org.bluez.Error.AuthenticationCanceled") {
        return {{"The pairing was cancelled"}, cancelled};
    }
    if (error.name == "org.bluez.Error.AuthenticationFailed" ||
        error.name == "org.bluez.Error.AuthenticationRejected") {
        return {{"The code was wrong, or one side refused to pair"}, rejected};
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

BluetoothError not_paired() {
    return {{"This device is not paired"}, BluetoothProblem::not_paired};
}

BluetoothError no_bluetooth() {
    return {{"There is no Bluetooth"}, BluetoothProblem::unavailable};
}

// The device chooses this. BlueZ fills in the address with dashes if there is none.
std::string name_of(std::string_view alias, const std::string &address) {
    auto dashes = address;
    std::ranges::replace(dashes, ':', '-');
    auto name = clean_honest_line(alias, limits::name);
    return name == dashes || name.find_first_not_of(' ') == std::string::npos ? address : name;
}

// From -100 dBm, which is hardly there, to -40, which is next to the computer.
int percent_of(int rssi) {
    return (std::clamp(rssi, -100, -40) + 100) * 20 / 60 * 5;
}

} // namespace

std::string_view to_string(BluetoothState state) noexcept {
    constexpr std::array<std::string_view, 5> names = {"disconnected", "connecting", "connected",
                                                       "disconnecting", "pairing"};
    return names.at(static_cast<std::size_t>(state));
}

const Property Bluetooth::adapter_properties[] = {
    property<&Adapter::powered>("Powered"),
};
const Property Bluetooth::device_properties[] = {
    property<&Device::adapter>("Adapter"), property<&Device::address>("Address"),
    property<&Device::alias>("Alias"),     property<&Device::icon>("Icon"),
    property<&Device::paired>("Paired"),   property<&Device::connected>("Connected"),
    property<&Device::trusted>("Trusted"), property<&Device::rssi>("RSSI"),
};
const Property Bluetooth::battery_properties[] = {
    property<&Device::battery>("Percentage"),
};

Bluetooth::Bluetooth(Bus &system)
    : bus_(system), discovery_end_(system.loop(), [this] { stop_discovery(); }),
      collect_(system.loop(), [this] { update(); }) {}

Bluetooth::~Bluetooth() {
    stop_discovery();
}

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

const std::vector<BluetoothDevice> &Bluetooth::nearby() {
    nearby_.read(0);
    return nearby_.list;
}

bool Bluetooth::discovering() {
    read(discovering_field);
    return discovering_;
}

const std::string &Bluetooth::ready_owner() const noexcept {
    static const std::string none;
    return known_ ? owner_ : none;
}

void Bluetooth::start() {
    service_.emplace(bus_, service_name, false, [this](const std::string &owner) {
        clear();
        owner_ = owner;
        known_ = owner.empty();
        if (!owner.empty()) {
            objects_.emplace(
                bus_, owner, "/",
                [this](std::string_view path, std::string_view interface, Reader *properties,
                       bool all) { receive(path, interface, properties, all); },
                [this](bool) {
                    if (!std::exchange(known_, true) || !nearby_.running) {
                        update();
                    } else if (!collect_.running()) {
                        collect_.start(100ms);
                    }
                });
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
    owner_.clear();
    known_ = false;
    if (!searching_.empty()) {
        tell_starters(std::unexpected(no_bluetooth()));
        stop_discovery();
    }
    collect_.stop();
    objects_.reset();
    adapters_.clear();
    devices_.clear();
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
            if (device->second.order == 0) {
                device->second.order = ++found_;
            }
            read_properties(*properties, device_properties, &device->second, all);
        } else {
            devices_.erase(device);
        }
    }
}

void Bluetooth::update() {
    collect_.stop();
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
        if (device.adapter == adapter_ && !adapter_.empty() && !is_nearby(device)) {
            next.push_back(describe(device));
        }
    }
    std::ranges::sort(next, {}, [](const BluetoothDevice &device) {
        return std::tuple(device.state != BluetoothState::connected &&
                              device.state != BluetoothState::disconnecting,
                          std::string_view(device.name), std::string_view(device.id));
    });
    set_field(*this, devices_field, list_, std::move(next));

    // BlueZ forgets a search when the radio is turned off.
    if (!searching_.empty() && (searching_ != adapter_ || (discovering_ && !powered_))) {
        stop_discovery();
    }
    if (known_ && searching_.empty() && !starters_.empty()) {
        ask_for_discovery();
    }
    if (nearby_.running) {
        list_nearby();
    }
    if (on_update) {
        on_update();
    }
}

// A device that we are pairing connects first. It stays in its place until that is done.
bool Bluetooth::is_nearby(const Device &device) {
    return !device.paired && (!device.connected || device.busy == BluetoothState::pairing);
}

BluetoothDevice Bluetooth::describe(const Device &device) {
    const auto battery = device.battery.value_or(-1);
    return {.id = device.address,
            .name = name_of(device.alias, device.address),
            .icon = clean_honest_line(device.icon, limits::name),
            .state = device.busy.value_or(device.connected ? BluetoothState::connected
                                                           : BluetoothState::disconnected),
            .battery = battery >= 0 && battery <= 100 ? device.battery : std::nullopt,
            .signal = device.rssi.transform(percent_of),
            .paired = device.paired,
            .trusted = device.trusted};
}

std::optional<BluetoothDevice> Bluetooth::device_at(std::string_view path) const {
    const auto found = devices_.find(path);
    return found == devices_.end() ? std::nullopt : std::optional(describe(found->second));
}

void Bluetooth::list_nearby() {
    std::vector<const Device *> found;
    for (const auto &[path, device] : devices_) {
        if (device.adapter == adapter_ && !adapter_.empty() && is_nearby(device)) {
            found.push_back(&device);
        }
    }
    std::ranges::sort(found, {}, &Device::order);
    std::vector<BluetoothDevice> next;
    next.reserve(found.size());
    for (const auto *device : found) {
        next.push_back(describe(*device));
    }
    set_field(nearby_, 0, nearby_.list, std::move(next));
}

void Bluetooth::Nearby::start() {
    running = true;
    hold_ = Hold(owner_);
    owner_.list_nearby();
}

void Bluetooth::Nearby::stop() noexcept {
    running = false;
    owner_.stop_discovery();
    list = {};
    hold_ = {};
}

void Bluetooth::set_discovery_limit(Loop::Duration limit) {
    discovery_limit_ = limit;
    if (discovering_) {
        discovery_end_.start(limit);
    }
}

void Bluetooth::start_discovery(Done done) {
    // Without another reader it ends a few seconds later.
    {
        const Untracked untracked;
        nearby_.read(0);
    }
    starters_.push_back(std::move(done));
    if (discovering_) {
        discovery_end_.start(discovery_limit_);
        tell_starters({});
    } else if (known_ && searching_.empty()) {
        ask_for_discovery();
    }
}

void Bluetooth::ask_for_discovery() {
    if (adapter_.empty()) {
        tell_starters(std::unexpected(no_bluetooth()));
        return;
    }
    searching_ = adapter_;
    const std::weak_ptr<Bluetooth *> alive = self_;
    bus_.run(bus_.method(owner_, adapter_, adapter_interface, "StartDiscovery"), Bus::patient,
             [alive, search = ++search_](const std::expected<void, BusError> &result) {
                 const auto self = alive.lock();
                 if (!self || (*self)->search_ != search || (*self)->searching_.empty()) {
                     return;
                 }
                 auto &it = **self;
                 if (result) {
                     it.discovery_end_.start(it.discovery_limit_);
                     set_field(it, discovering_field, it.discovering_, true);
                     it.tell_starters({});
                 } else {
                     it.tell_starters(std::unexpected(explain(result.error())));
                     // It may begin after all if the answer is only late.
                     if (result.error().timed_out()) {
                         it.stop_discovery();
                     }
                     it.searching_.clear();
                 }
             });
}

void Bluetooth::stop_discovery() noexcept {
    discovery_end_.stop();
    if (!searching_.empty() && !owner_.empty()) {
        bus_.send(bus_.method(owner_, searching_, adapter_interface, "StopDiscovery"));
    }
    searching_.clear();
    set_field(*this, discovering_field, discovering_, false);
    tell_starters(
        std::unexpected(BluetoothError{{"The search was stopped"}, BluetoothProblem::cancelled}));
}

void Bluetooth::tell_starters(const std::expected<void, BluetoothError> &result) {
    for (auto &done : std::exchange(starters_, {})) {
        if (done) {
            bus_.loop().defer([done = std::move(done), result] { done(result); });
        }
    }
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
        fail(std::move(done), no_bluetooth());
        return;
    }
    bus_.run(set_property(bus_, {owner_, adapter_, adapter_interface}, "Powered")
                 .add("v", "b", powered ? 1 : 0),
             Bus::patient, explained(std::move(done)));
}

// The device must exist.
void Bluetooth::run(std::string_view id, const char *method, BluetoothState busy, Bus::Done done) {
    const auto found = find(id);
    // A newer request takes over. Its number tells whose answer this is.
    auto &device = found->second;
    device.busy = busy;
    const auto request = device.request = ++requests_;
    const std::weak_ptr<Bluetooth *> alive = self_;
    bus_.run(bus_.method(owner_, found->first, device_interface, method),
             busy == BluetoothState::pairing ? pair_limit : connect_limit,
             [alive, request, path = found->first,
              done = std::move(done)](const std::expected<void, BusError> &result) {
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

// Whether nothing speaks against a new request. Otherwise the caller hears why.
bool Bluetooth::may_run(std::string_view id, BluetoothError unknown, Done &done) {
    const auto found = find(id);
    if (found == devices_.end()) {
        fail(std::move(done), std::move(unknown));
        return false;
    }
    if (found->second.busy == BluetoothState::pairing) {
        fail(std::move(done), {{"The device is being paired"}, BluetoothProblem::busy});
        return false;
    }
    return true;
}

void Bluetooth::connect(std::string_view id, Done done) {
    if (may_run(id, not_paired(), done)) {
        run(id, "Connect", BluetoothState::connecting, explained(std::move(done)));
    }
}

void Bluetooth::disconnect(std::string_view id, Done done) {
    if (may_run(id, not_paired(), done)) {
        run(id, "Disconnect", BluetoothState::disconnecting, explained(std::move(done)));
    }
}

void Bluetooth::pair(std::string_view id, Done done) {
    if (!may_run(id, {{"This device is not nearby anymore"}, BluetoothProblem::no_answer}, done)) {
        return;
    }
    run(id, "Pair", BluetoothState::pairing,
        [&bus = bus_, owner = owner_, path = find(id)->first,
         done = explained(std::move(done))](const std::expected<void, BusError> &result) {
            // BlueZ would go on, and nobody would hear how it ends.
            if (!result && result.error().timed_out()) {
                bus.send(bus.method(owner, path, device_interface, "CancelPairing"));
            }
            if (done) {
                const bool paired = !result && result.error().name == already_paired;
                done(paired ? std::expected<void, BusError>() : result);
            }
        });
}

void Bluetooth::cancel_pairing(std::string_view id) {
    if (const auto found = find(id); found != devices_.end()) {
        bus_.send(bus_.method(owner_, found->first, device_interface, "CancelPairing"));
    }
}

void Bluetooth::trust(std::string_view id, bool trusted, Done done) {
    const auto found = find(id);
    if (found == devices_.end()) {
        fail(std::move(done), not_paired());
        return;
    }
    bus_.run(set_property(bus_, {owner_, found->first, device_interface}, "Trusted")
                 .add("v", "b", trusted ? 1 : 0),
             Bus::patient, explained(std::move(done)));
}

void Bluetooth::forget(std::string_view id, Done done) {
    const auto found = find(id);
    if (found == devices_.end()) {
        fail(std::move(done), not_paired());
        return;
    }
    bus_.run(bus_.method(owner_, adapter_, adapter_interface, "RemoveDevice")
                 .add("o", found->first.c_str()),
             Bus::patient, explained(std::move(done)));
}

} // namespace minnow
