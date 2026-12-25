#pragma once

#include "service/bus_properties.hpp"

#include <functional>
#include <optional>
#include <string>

// What the services that talk to NetworkManager share.
namespace minnow::network_manager {

inline constexpr const char *name = "org.freedesktop.NetworkManager";
inline constexpr const char *path = "/org/freedesktop/NetworkManager";
inline constexpr const char *manager = "org.freedesktop.NetworkManager";
inline constexpr const char *device = "org.freedesktop.NetworkManager.Device";
inline constexpr const char *wireless = "org.freedesktop.NetworkManager.Device.Wireless";
inline constexpr const char *access_point = "org.freedesktop.NetworkManager.AccessPoint";
inline constexpr const char *active = "org.freedesktop.NetworkManager.Connection.Active";
inline constexpr const char *profile = "org.freedesktop.NetworkManager.Settings.Connection";
inline constexpr const char *ip4 = "org.freedesktop.NetworkManager.IP4Config";
inline constexpr const char *ip6 = "org.freedesktop.NetworkManager.IP6Config";

// Of an active connection.
enum : std::uint32_t { state_activating = 1, state_activated = 2, state_deactivated = 4 };

struct AccessPoint {
    // The bytes of the network's name, which may not be valid text.
    std::string ssid;
    std::uint8_t strength = 0;
    std::uint32_t flags = 0;
    std::uint32_t wpa = 0;
    std::uint32_t rsn = 0;
};
bool read_ssid(Reader *value, void *access_point);
inline constexpr Property access_point_properties[] = {
    {"Ssid", read_ssid},
    property<&AccessPoint::strength>("Strength"),
    property<&AccessPoint::flags>("Flags"),
    property<&AccessPoint::wpa>("WpaFlags"),
    property<&AccessPoint::rsn>("RsnFlags"),
};

// NetworkManager writes "/" for no object.
inline bool is_object(const std::string &path) {
    return path.size() > 1;
}

// A copy of an object that another object points to.
template <typename Raw> struct Linked {
    Raw raw;
    std::optional<Mirror> mirror;

    void follow(Bus &bus, const std::string &owner, const std::string &path, const char *interface,
                std::span<const Property> properties, const std::function<void()> &changed) {
        if (mirror && mirror->target().path == path) {
            return;
        }
        mirror.reset();
        raw = {};
        if (is_object(path)) {
            mirror.emplace(bus, Mirror::Target{owner, path, interface}, properties, &raw, changed);
        }
    }
    void clear() noexcept {
        mirror.reset();
        raw = {};
    }
    // Still waiting for the first answer.
    bool waiting() const noexcept { return mirror && !mirror->loaded() && !mirror->error(); }
};

} // namespace minnow::network_manager
