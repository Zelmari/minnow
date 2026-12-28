#pragma once

#include "base/reactive.hpp"
#include "service/bus_properties.hpp"

#include <cstdint>
#include <expected>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace minnow {

enum class BluetoothState : std::uint8_t { disconnected, connecting, connected, disconnecting };
std::string_view to_string(BluetoothState state) noexcept;

enum class BluetoothProblem : std::uint8_t {
    no_answer,
    off,
    blocked,
    busy,
    not_paired,
    denied,
    unavailable,
    failed
};

struct BluetoothError : Error {
    BluetoothProblem problem = BluetoothProblem::failed;
};

struct BluetoothDevice {
    // The address, such as "AA:BB:CC:DD:EE:FF".
    std::string id;
    std::string name;
    // For the icon theme, such as "audio-headset". May be empty.
    std::string icon;
    BluetoothState state = BluetoothState::disconnected;
    // Percent, if the device says.
    std::optional<int> battery;
    bool operator==(const BluetoothDevice &) const = default;
};

// Bluetooth from BlueZ: the radio and the devices that are paired.
//
// Pairing is not here yet. It needs an object of ours that BlueZ asks for codes
// (org.bluez.Agent1). Bus::serve() can offer it and answer after the user has.
// Finding new devices belongs to it, as a service that scans while it is used.
class Bluetooth final : public Service {
  public:
    explicit Bluetooth(Bus &system) : bus_(system) {}

    enum : Field { available_field, powered_field, devices_field };
    // Whether there is a Bluetooth radio.
    bool available();
    bool powered();
    // Connected ones first, then by name.
    const std::vector<BluetoothDevice> &devices();

    using Done = std::function<void(std::expected<void, BluetoothError>)>;
    void power(bool powered, Done done);
    // Connecting can take a minute, for example if the device is off.
    void connect(std::string_view id, Done done);
    void disconnect(std::string_view id, Done done);
    // Ends the pairing.
    void forget(std::string_view id, Done done);

    static constexpr Loop::Duration connect_limit = std::chrono::seconds(60);

  private:
    struct Adapter {
        bool powered = false;
    };
    struct Device {
        std::string adapter;
        std::string address;
        std::string alias;
        std::string icon;
        bool paired = false;
        bool connected = false;
        std::optional<int> battery;
        // What we asked for and have no answer to yet.
        std::optional<BluetoothState> busy;
        unsigned request = 0;
    };
    static const Property adapter_properties[];
    static const Property device_properties[];
    static const Property battery_properties[];

    void start() override;
    void stop() noexcept override;
    void clear() noexcept;
    void receive(std::string_view path, std::string_view interface, Reader *properties, bool all);
    void update();
    std::map<std::string, Device, std::less<>>::iterator find(std::string_view id);
    void run(std::string_view id, const char *method, BluetoothState busy, Done done);
    void finish(const std::string &path, unsigned request);
    void fail(Done done, BluetoothError error);

    Bus &bus_;
    bool available_ = false;
    bool powered_ = false;
    std::vector<BluetoothDevice> list_;
    std::string owner_;
    // The radio in use.
    std::string adapter_;
    std::optional<NameWatch> service_;
    std::optional<ObjectList> objects_;
    std::map<std::string, Adapter, std::less<>> adapters_;
    std::map<std::string, Device, std::less<>> devices_;
    unsigned requests_ = 0;
    // Tells calls that outlive this object.
    std::shared_ptr<Bluetooth *> self_ = std::make_shared<Bluetooth *>(this);
};

} // namespace minnow
