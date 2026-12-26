#pragma once

#include "base/reactive.hpp"
#include "service/network_manager.hpp"

#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace minnow {

enum class NetworkKind : std::uint8_t { none, wifi, ethernet, mobile, other };
enum class NetworkState : std::uint8_t { disconnected, connecting, connected };
// How much of the internet can be reached. A portal wants a login first.
enum class Internet : std::uint8_t { unknown, none, portal, limited, full };
std::string_view to_string(NetworkKind kind) noexcept;
std::string_view to_string(NetworkState state) noexcept;
std::string_view to_string(Internet internet) noexcept;

// The connection this computer uses, from NetworkManager. It follows only the
// few objects involved. For the list of Wi-Fi networks see wifi.hpp.
class Network final : public Service {
  public:
    explicit Network(Bus &system) : bus_(system) {}

    enum : Field {
        available_field,
        kind_field,
        state_field,
        name_field,
        signal_field,
        internet_field,
        addresses_field,
        vpns_field,
        wifi_enabled_field
    };
    // Whether NetworkManager runs.
    bool available();
    NetworkKind kind();
    NetworkState state();
    // The name of the Wi-Fi network or connection, or empty.
    const std::string &name();
    // Percent. Small changes are left out. Empty if this is not Wi-Fi.
    std::optional<int> signal();
    Internet internet();
    // IPv4 before IPv6, without the ones that only work on the local link.
    const std::vector<std::string> &addresses();
    // The names of the VPNs that are connected.
    const std::vector<std::string> &vpns();
    bool wifi_enabled();

    void enable_wifi(bool enabled, Bus::Done done);
    // Stays disconnected until the user connects again.
    void disconnect(Bus::Done done);

  private:
    struct Manager {
        std::uint32_t connectivity = 0;
        std::string primary;
        std::string activating;
        std::vector<std::string> active;
        bool wifi_enabled = false;
    };
    struct Connection {
        std::string id;
        std::string type;
        std::uint32_t state = 0;
        std::vector<std::string> devices;
        std::string ip4;
        std::string ip6;
        bool vpn = false;
        bool is_vpn() const;
    };
    struct Wireless {
        std::string access_point;
    };
    struct Addresses {
        std::vector<std::string> list;
    };
    struct Values {
        bool available = false;
        NetworkKind kind = NetworkKind::none;
        NetworkState state = NetworkState::disconnected;
        std::string name;
        std::optional<int> signal;
        Internet internet = Internet::unknown;
        std::vector<std::string> addresses;
        std::vector<std::string> vpns;
        bool wifi_enabled = false;
    };
    using Active = network_manager::Linked<Connection>;
    static const Property manager_properties[];
    static const Property connection_properties[];
    static const Property wireless_properties[];
    static const Property address_properties[];

    void start() override;
    void stop() noexcept override;
    void clear() noexcept;
    void update();
    const Active *choose() const;
    void show(Values next);

    Bus &bus_;
    Values values_;
    std::string owner_;
    std::string device_;
    std::optional<NameWatch> service_;
    network_manager::Linked<Manager> manager_;
    std::vector<std::unique_ptr<Active>> active_;
    network_manager::Linked<Wireless> wireless_;
    network_manager::Linked<network_manager::AccessPoint> access_point_;
    network_manager::Linked<Addresses> ip4_;
    network_manager::Linked<Addresses> ip6_;
};

} // namespace minnow
