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

enum class BluetoothState : std::uint8_t {
    disconnected,
    connecting,
    connected,
    disconnecting,
    pairing
};
std::string_view to_string(BluetoothState state) noexcept;

enum class BluetoothProblem : std::uint8_t {
    no_answer,
    off,
    blocked,
    busy,
    not_paired,
    rejected,
    cancelled,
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
    // Percent, in steps of 5, while BlueZ hears the device.
    std::optional<int> signal;
    bool paired = false;
    // May connect by itself.
    bool trusted = false;
    bool operator==(const BluetoothDevice &) const = default;
};

// Bluetooth from BlueZ: the radio, the devices that are paired and those nearby.
// BluetoothAgent answers the questions that come up while pairing.
class Bluetooth final : public Service {
  public:
    explicit Bluetooth(Bus &system);
    ~Bluetooth() override;

    enum : Field { available_field, powered_field, devices_field, discovering_field };
    // Whether there is a Bluetooth radio.
    bool available();
    bool powered();
    // Paired or connected. Connected ones first, then by name.
    const std::vector<BluetoothDevice> &devices();
    // The others that BlueZ knows, in the order in which they were found. Reading
    // them does not search, but a search ends when nobody reads them anymore.
    const std::vector<BluetoothDevice> &nearby();
    // Whether we search. Other programs may do so too.
    bool discovering();

    using Done = std::function<void(std::expected<void, BluetoothError>)>;
    void power(bool powered, Done done);
    // Searches for the time limit. Starting again begins a new one.
    void start_discovery(Done done);
    void stop_discovery() noexcept;
    void set_discovery_limit(Loop::Duration limit);
    // BlueZ asks the agent of this connection to the bus if it needs an answer.
    void pair(std::string_view id, Done done);
    // Then pair() fails.
    void cancel_pairing(std::string_view id);
    void trust(std::string_view id, bool trusted, Done done);
    // Connecting can take a minute, for example if the device is off.
    void connect(std::string_view id, Done done);
    void disconnect(std::string_view id, Done done);
    // Ends the pairing.
    void forget(std::string_view id, Done done);

    // For the agent: the unique name of BlueZ once its devices are known, or empty.
    const std::string &ready_owner() const noexcept;
    std::optional<BluetoothDevice> device_at(std::string_view path) const;
    // Runs after anything has changed.
    std::function<void()> on_update;

    static constexpr Loop::Duration connect_limit = std::chrono::seconds(60);
    // Long enough for several questions.
    static constexpr Loop::Duration pair_limit = std::chrono::minutes(3);

  private:
    class Nearby final : public Service {
      public:
        explicit Nearby(Bluetooth &owner) : owner_(owner) {}
        std::vector<BluetoothDevice> list;
        bool running = false;

      private:
        void start() override;
        void stop() noexcept override;
        Bluetooth &owner_;
        Hold hold_;
    };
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
        bool trusted = false;
        std::optional<int> battery;
        std::optional<int> rssi; // in dBm
        unsigned order = 0;      // in which they appeared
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
    void list_nearby();
    static BluetoothDevice describe(const Device &device);
    static bool is_nearby(const Device &device);
    bool may_run(std::string_view id, BluetoothError unknown, Done &done);
    void ask_for_discovery();
    void tell_starters(const std::expected<void, BluetoothError> &result);
    std::map<std::string, Device, std::less<>>::iterator find(std::string_view id);
    void run(std::string_view id, const char *method, BluetoothState busy, Bus::Done done);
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
    unsigned found_ = 0;
    // BlueZ has listed its devices, or is not there.
    bool known_ = false;
    bool discovering_ = false;
    // The radio that was asked to search, or empty.
    std::string searching_;
    unsigned search_ = 0;
    // Who wants to hear whether the search has begun.
    std::vector<Done> starters_;
    Loop::Duration discovery_limit_ = std::chrono::minutes(1);
    Loop::Timer discovery_end_;
    // Nearby devices report their signal many times in a second.
    Loop::Timer collect_;
    Nearby nearby_{*this};
    // Tells calls that outlive this object.
    std::shared_ptr<Bluetooth *> self_ = std::make_shared<Bluetooth *>(this);
};

} // namespace minnow
