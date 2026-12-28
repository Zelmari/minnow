#include "service/network.hpp"

#include "service/set_field.hpp"

#include <algorithm>
#include <array>
#include <cstdlib>

namespace minnow {

namespace nm = network_manager;

namespace {

constexpr std::size_t max_connections = 16;
constexpr std::size_t max_addresses = 16;
// Percent. Wi-Fi strength never stands still.
constexpr int signal_step = 5;

NetworkKind kind_of(const std::string &type) {
    if (type == "802-11-wireless") {
        return NetworkKind::wifi;
    }
    if (type == "802-3-ethernet") {
        return NetworkKind::ethernet;
    }
    return type == "gsm" || type == "cdma" || type == "bluetooth" ? NetworkKind::mobile
                                                                  : NetworkKind::other;
}

Internet internet_of(std::uint32_t connectivity) {
    constexpr std::array values = {Internet::unknown, Internet::none, Internet::portal,
                                   Internet::limited, Internet::full};
    return connectivity < values.size() ? values[connectivity] : Internet::unknown;
}

} // namespace

bool nm::read_ssid(Reader *value, void *access_point) {
    std::string next;
    if (std::span<const std::uint8_t> bytes; value && value->read(bytes)) {
        // The standard allows 32 bytes.
        next.assign(bytes.begin(), bytes.begin() + static_cast<std::ptrdiff_t>(
                                                       std::min<std::size_t>(bytes.size(), 32)));
    }
    auto &ssid = static_cast<AccessPoint *>(access_point)->ssid;
    return std::exchange(ssid, next) != next;
}

std::string_view to_string(NetworkKind kind) noexcept {
    constexpr std::array<std::string_view, 5> names = {"none", "wifi", "ethernet", "mobile",
                                                       "other"};
    return names.at(static_cast<std::size_t>(kind));
}

std::string_view to_string(NetworkState state) noexcept {
    constexpr std::array<std::string_view, 3> names = {"disconnected", "connecting", "connected"};
    return names.at(static_cast<std::size_t>(state));
}

std::string_view to_string(Internet internet) noexcept {
    constexpr std::array<std::string_view, 5> names = {"unknown", "none", "portal", "limited",
                                                       "full"};
    return names.at(static_cast<std::size_t>(internet));
}

const Property Network::manager_properties[] = {
    property<&Manager::connectivity>("Connectivity"),
    property<&Manager::primary>("PrimaryConnection"),
    property<&Manager::activating>("ActivatingConnection"),
    property<&Manager::active>("ActiveConnections"),
    property<&Manager::wifi_enabled>("WirelessEnabled"),
};
const Property Network::connection_properties[] = {
    property<&Connection::id>("Id"),         property<&Connection::type>("Type"),
    property<&Connection::state>("State"),   property<&Connection::devices>("Devices"),
    property<&Connection::ip4>("Ip4Config"), property<&Connection::ip6>("Ip6Config"),
    property<&Connection::vpn>("Vpn"),
};
const Property Network::wireless_properties[] = {
    property<&Wireless::access_point>("ActiveAccessPoint"),
};
const Property Network::address_properties[] = {
    {"AddressData",
     [](Reader *value, void *object) {
         std::vector<std::string> next;
         if (value) {
             value->array([&](Reader &) {
                 value->dictionary([&](std::string_view key, Reader &) {
                     std::string address;
                     if (key == "address" && next.size() < max_addresses && value->read(address) &&
                         address.size() < 64 && !address.starts_with("fe80:")) {
                         next.push_back(std::move(address));
                     }
                 });
             });
         }
         auto &list = static_cast<Addresses *>(object)->list;
         return std::exchange(list, next) != next;
     }},
};

bool Network::Connection::is_vpn() const {
    // Programs such as Tailscale show up as a tunnel.
    return vpn || type == "vpn" || type == "wireguard" || type == "tun";
}

bool Network::available() {
    read(available_field);
    return values_.available;
}

NetworkKind Network::kind() {
    read(kind_field);
    return values_.kind;
}

NetworkState Network::state() {
    read(state_field);
    return values_.state;
}

const std::string &Network::name() {
    read(name_field);
    return values_.name;
}

std::optional<int> Network::signal() {
    read(signal_field);
    return values_.signal;
}

Internet Network::internet() {
    read(internet_field);
    return values_.internet;
}

const std::vector<std::string> &Network::addresses() {
    read(addresses_field);
    return values_.addresses;
}

const std::vector<std::string> &Network::vpns() {
    read(vpns_field);
    return values_.vpns;
}

bool Network::wifi_enabled() {
    read(wifi_enabled_field);
    return values_.wifi_enabled;
}

void Network::start() {
    service_.emplace(bus_, nm::name, false, [this](const std::string &owner) {
        clear();
        owner_ = owner;
        if (owner.empty()) {
            show({});
            return;
        }
        manager_.follow(bus_, owner, nm::path, nm::manager, manager_properties,
                        [this] { update(); });
    });
}

void Network::stop() noexcept {
    service_.reset();
    clear();
    show({});
}

void Network::clear() noexcept {
    manager_.clear();
    active_.clear();
    wireless_.clear();
    access_point_.clear();
    ip4_.clear();
    ip6_.clear();
    device_.clear();
    owner_.clear();
}

const Network::Active *Network::choose() const {
    const auto find = [&](const auto &accept) -> const Active * {
        const auto found = std::ranges::find_if(active_, [&](const auto &item) {
            return item->mirror->loaded() && !item->raw.is_vpn() &&
                   item->raw.state < nm::state_deactivated && accept(*item);
        });
        return found == active_.end() ? nullptr : found->get();
    };
    const auto has_path = [](const std::string &path) {
        return [&path](const Active &item) { return item.mirror->target().path == path; };
    };
    // The primary connection has the default route. With a VPN that may be the VPN.
    if (const auto *primary = find(has_path(manager_.raw.primary))) {
        return primary;
    }
    const auto usual = [](const Active &item) {
        return kind_of(item.raw.type) != NetworkKind::other;
    };
    if (const auto *connected = find([&](const Active &item) {
            return usual(item) && item.raw.state == nm::state_activated;
        })) {
        return connected;
    }
    return find([&](const Active &item) {
        return usual(item) &&
               (item.raw.state == nm::state_activating || has_path(manager_.raw.activating)(item));
    });
}

void Network::update() {
    const auto changed = [this] { update(); };
    if (!manager_.mirror || !manager_.mirror->loaded()) {
        show({});
        return;
    }
    auto &paths = manager_.raw.active;
    if (paths.size() > max_connections) {
        paths.resize(max_connections);
    }
    std::erase_if(active_, [&](const auto &item) {
        return !std::ranges::contains(paths, item->mirror->target().path);
    });
    for (const auto &path : paths) {
        if (nm::is_object(path) && !std::ranges::any_of(active_, [&](const auto &item) {
                return item->mirror->target().path == path;
            })) {
            active_.push_back(std::make_unique<Active>());
            active_.back()->follow(bus_, owner_, path, nm::active, connection_properties, changed);
        }
    }

    const auto *active = choose();
    const auto *connection = active ? &active->raw : nullptr;
    const auto kind = connection ? kind_of(connection->type) : NetworkKind::none;
    device_ = connection && !connection->devices.empty() ? connection->devices.front() : "";
    wireless_.follow(bus_, owner_, kind == NetworkKind::wifi ? device_ : "", nm::wireless,
                     wireless_properties, changed);
    access_point_.follow(bus_, owner_, wireless_.raw.access_point, nm::access_point,
                         nm::access_point_properties, changed);
    ip4_.follow(bus_, owner_, connection ? connection->ip4 : "", nm::ip4, address_properties,
                changed);
    ip6_.follow(bus_, owner_, connection ? connection->ip6 : "", nm::ip6, address_properties,
                changed);
    // Showing half of the new state would flicker.
    if (std::ranges::any_of(active_, [](const auto &item) { return item->waiting(); }) ||
        wireless_.waiting() || access_point_.waiting() || ip4_.waiting() || ip6_.waiting()) {
        return;
    }

    Values next;
    next.available = true;
    next.wifi_enabled = manager_.raw.wifi_enabled;
    next.internet = internet_of(manager_.raw.connectivity);
    next.kind = kind;
    if (connection) {
        next.state = connection->state == nm::state_activated ? NetworkState::connected
                                                              : NetworkState::connecting;
        next.name = cut(access_point_.raw.ssid.empty() ? connection->id : access_point_.raw.ssid,
                        limits::name);
    }
    if (access_point_.mirror) {
        next.signal = std::min<int>(access_point_.raw.strength, 100);
        const auto &old = values_.signal;
        if (old && next.name == values_.name && std::abs(*old - *next.signal) < signal_step) {
            next.signal = old;
        }
    }
    next.addresses = ip4_.raw.list;
    next.addresses.insert(next.addresses.end(), ip6_.raw.list.begin(), ip6_.raw.list.end());
    for (const auto &item : active_) {
        if (item->raw.is_vpn() && item->raw.state == nm::state_activated) {
            next.vpns.push_back(cut(item->raw.id, limits::name));
        }
    }
    std::ranges::sort(next.vpns);
    show(std::move(next));
}

void Network::show(Values next) {
    set_field(*this, available_field, values_.available, next.available);
    set_field(*this, kind_field, values_.kind, next.kind);
    set_field(*this, state_field, values_.state, next.state);
    set_field(*this, name_field, values_.name, std::move(next.name));
    set_field(*this, signal_field, values_.signal, next.signal);
    set_field(*this, internet_field, values_.internet, next.internet);
    set_field(*this, addresses_field, values_.addresses, std::move(next.addresses));
    set_field(*this, vpns_field, values_.vpns, std::move(next.vpns));
    set_field(*this, wifi_enabled_field, values_.wifi_enabled, next.wifi_enabled);
}

void Network::enable_wifi(bool enabled, Bus::Done done) {
    bus_.run(set_property(bus_, {nm::name, nm::path, nm::manager}, "WirelessEnabled")
                 .add("v", "b", enabled ? 1 : 0)
                 .may_ask(),
             std::chrono::minutes(2), std::move(done));
}

void Network::disconnect(Bus::Done done) {
    // Without a device, the answer says whether NetworkManager is there at all.
    bus_.run(bus_.method(nm::name, device_.empty() ? nm::path : device_, nm::device, "Disconnect")
                 .may_ask(),
             std::chrono::minutes(2), std::move(done));
}

} // namespace minnow
