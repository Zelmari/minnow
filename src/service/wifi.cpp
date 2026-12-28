#include "service/wifi.hpp"

#include "service/set_field.hpp"

#include <algorithm>
#include <array>
#include <cerrno>
#include <cstring>
#include <tuple>

namespace minnow {

namespace nm = network_manager;
using namespace std::chrono_literals;

namespace {

constexpr const char *settings_path = "/org/freedesktop/NetworkManager/Settings";
constexpr const char *security_section = "802-11-wireless-security";
constexpr std::size_t max_access_points = 512;
constexpr std::uint32_t wifi_device = 2;
constexpr std::uint32_t device_disconnected = 30;
constexpr std::uint32_t device_activated = 100;
constexpr std::uint32_t device_failed = 120;

WifiSecurity security_of(const nm::AccessPoint &point) {
    constexpr std::uint32_t privacy = 0x1;
    constexpr std::uint32_t passphrase = 0x100 | 0x400; // WPA2 and WPA3
    constexpr std::uint32_t enterprise = 0x200 | 0x2000;
    const auto flags = point.wpa | point.rsn;
    if ((flags & passphrase) != 0) {
        return WifiSecurity::personal;
    }
    if ((flags & enterprise) != 0) {
        return WifiSecurity::enterprise;
    }
    // Encrypted without a password looks like this too, but has other flags.
    return (point.flags & privacy) != 0 && flags == 0 ? WifiSecurity::wep : WifiSecurity::open;
}

WifiSecurity security_of(std::string_view key_management) {
    if (key_management == "wpa-psk" || key_management == "sae") {
        return WifiSecurity::personal;
    }
    if (key_management.starts_with("wpa-eap")) {
        return WifiSecurity::enterprise;
    }
    return key_management == "none" || key_management == "ieee8021x" ? WifiSecurity::wep
                                                                     : WifiSecurity::open;
}

std::string id_of(std::string_view ssid, WifiSecurity security) {
    constexpr std::string_view hex = "0123456789abcdef";
    std::string id(to_string(security));
    id += '-';
    for (const char c : ssid) {
        const auto byte = static_cast<unsigned char>(c);
        id += {hex[byte >> 4], hex[byte & 15]};
    }
    return id;
}

WifiError wifi_error(WifiProblem problem, std::string message) {
    return {{std::move(message), 0}, problem};
}

WifiError wifi_error(const BusError &error) {
    return wifi_error(wifi_problem(error), error.message);
}

const char *password_key(WifiSecurity security) {
    return security == WifiSecurity::wep ? "wep-key0" : "psk";
}

// Copies the settings of a profile and replaces only the password, so nothing
// that Minnow does not know about gets lost.
void copy_settings(const Message &from, Message &to, const char *key, const std::string &password) {
    auto *source = from.get();
    auto *target = to.get();
    bool replaced = false;
    const auto add_password = [&] {
        to.open('e', "sv").add("s", key).add("v", "s", password.c_str()).close();
        replaced = true;
    };
    sd_bus_message_rewind(source, true);
    to.open('a', "{sa{sv}}");
    if (sd_bus_message_enter_container(source, 'a', "{sa{sv}}") <= 0) {
        to.check(-EBADMSG);
        return;
    }
    while (to && sd_bus_message_enter_container(source, 'e', "sa{sv}") > 0) {
        const char *section = nullptr;
        if (sd_bus_message_read(source, "s", &section) <= 0 ||
            sd_bus_message_enter_container(source, 'a', "{sv}") < 0) {
            to.check(-EBADMSG);
            return;
        }
        const bool secured = std::strcmp(section, security_section) == 0;
        to.open('e', "sa{sv}").add("s", section).open('a', "{sv}");
        while (to && sd_bus_message_enter_container(source, 'e', "sv") > 0) {
            const char *name = nullptr;
            if (sd_bus_message_read(source, "s", &name) <= 0) {
                to.check(-EBADMSG);
                return;
            }
            if (secured && std::strcmp(name, key) == 0) {
                to.check(sd_bus_message_skip(source, "v"));
            } else {
                to.open('e', "sv").add("s", name);
                if (to) {
                    to.check(sd_bus_message_copy(target, source, false));
                }
                to.close();
            }
            to.check(sd_bus_message_exit_container(source));
        }
        if (secured) {
            add_password();
        }
        to.close().close();
        sd_bus_message_exit_container(source);
        sd_bus_message_exit_container(source);
    }
    if (!replaced) {
        to.open('e', "sa{sv}").add("s", security_section).open('a', "{sv}");
        add_password();
        to.close().close();
    }
    to.close();
}

} // namespace

std::string_view to_string(WifiSecurity security) noexcept {
    constexpr std::array<std::string_view, 4> names = {"open", "wep", "personal", "enterprise"};
    return names.at(static_cast<std::size_t>(security));
}

std::string_view to_string(WifiProblem problem) noexcept {
    constexpr std::array<std::string_view, 9> names = {
        "password_required", "password_rejected", "timed_out", "not_found", "no_address", "denied",
        "cancelled",         "unavailable",       "failed"};
    return names.at(static_cast<std::size_t>(problem));
}

WifiProblem wifi_problem(const BusError &error) noexcept {
    return error.timed_out()     ? WifiProblem::timed_out
           : error.denied()      ? WifiProblem::denied
           : error.unavailable() ? WifiProblem::unavailable
                                 : WifiProblem::failed;
}

// One try to connect to one network.
class WifiNetworks::Attempt {
  public:
    struct Target {
        std::string owner;
        std::string device;
        std::string access_point;
        std::string profile; // empty: there is none yet
        WifiSecurity security = WifiSecurity::open;
    };

    Attempt(Bus &bus, Target target, std::string password, Done done)
        : bus_(bus), target_(std::move(target)), password_(std::move(password)),
          done_(std::move(done)), limit_(bus.loop(), [this] {
              fail(wifi_error(WifiProblem::timed_out, "The network did not answer in time"));
          }) {
        // The outcome arrives as signals, maybe before the answer to the call.
        connections_ =
            bus_.match({.sender = target_.owner, .interface = nm::active, .member = "StateChanged"},
                       [this](const Message &signal) { connection_changed(signal); });
        devices_ = bus_.match({.sender = target_.owner,
                               .path = target_.device,
                               .interface = nm::device,
                               .member = "StateChanged"},
                              [this](const Message &signal) { device_changed(signal); });
        limit_.start(connect_limit);
        if (target_.profile.empty()) {
            add_profile();
        } else if (password_.empty()) {
            activate();
        } else {
            read_profile();
        }
    }
    Attempt(const Attempt &) = delete;
    Attempt &operator=(const Attempt &) = delete;
    ~Attempt() { forget_password(); }

    void cancel() {
        if (!connection_.empty()) {
            bus_.send(bus_.method(target_.owner, nm::path, nm::manager, "DeactivateConnection")
                          .add("o", connection_.c_str()));
        }
        fail(wifi_error(WifiProblem::cancelled, "Cancelled"));
    }

  private:
    void forget_password() noexcept {
        for (auto *password : {&password_, &old_password_}) {
            explicit_bzero(password->data(), password->size());
            password->clear();
        }
    }

    void add_profile() {
        auto message =
            bus_.method(target_.owner, nm::path, nm::manager, "AddAndActivateConnection2");
        message.secret().may_ask().open('a', "{sa{sv}}");
        if (!password_.empty()) {
            message.open('e', "sa{sv}").add("s", security_section).open('a', "{sv}");
            message.open('e', "sv")
                .add("s", password_key(target_.security))
                .add("v", "s", password_.c_str())
                .close();
            message.close().close();
        }
        // Kept in memory until it has worked once.
        message.close()
            .add("oo", target_.device.c_str(), target_.access_point.c_str())
            .add("a{sv}", 1, "persist", "s", "memory");
        added_ = true;
        call_ = bus_.call(std::move(message), connect_limit,
                          [this](const Bus::Reply &reply) { started(reply, true); });
    }

    void read_profile() {
        call_ = bus_.call(bus_.method(target_.owner, target_.profile, nm::profile, "GetSettings"),
                          Bus::patient, [this](const Bus::Reply &reply) {
                              if (!reply) {
                                  fail(wifi_error(reply.error()));
                                  return;
                              }
                              settings_ = *reply;
                              read_old_password();
                          });
    }

    // To put it back if the new one does not work.
    void read_old_password() {
        call_ = bus_.call(bus_.method(target_.owner, target_.profile, nm::profile, "GetSecrets")
                              .may_ask()
                              .add("s", security_section),
                          connect_limit, [this](const Bus::Reply &reply) {
                              if (reply) {
                                  Message(*reply).secret();
                                  auto reader = reply->read();
                                  reader.dictionary([&](std::string_view, Reader &) {
                                      reader.dictionary([&](std::string_view key, Reader &) {
                                          if (key == password_key(target_.security)) {
                                              reader.read(old_password_);
                                          }
                                      });
                                  });
                              } else if (auto error = wifi_error(reply.error());
                                         error.problem == WifiProblem::denied) {
                                  fail(std::move(error));
                                  return;
                              }
                              // Without an old one there is nothing to lose.
                              change_profile();
                          });
    }

    void change_profile() {
        constexpr std::uint32_t in_memory = 0x2;
        call_ =
            bus_.call(update(password_, in_memory), connect_limit, [this](const Bus::Reply &reply) {
                if (reply) {
                    changed_ = true;
                    activate();
                } else {
                    fail(wifi_error(reply.error()));
                }
            });
    }

    // Changes the password in the profile.
    Message update(const std::string &password, std::uint32_t where) {
        auto message = bus_.method(target_.owner, target_.profile, nm::profile, "Update2");
        message.secret().may_ask();
        copy_settings(settings_, message, password_key(target_.security), password);
        message.add("u", where).add("a{sv}", 0);
        return message;
    }

    void activate() {
        call_ =
            bus_.call(bus_.method(target_.owner, nm::path, nm::manager, "ActivateConnection")
                          .may_ask()
                          .add("ooo", target_.profile.c_str(), target_.device.c_str(),
                               target_.access_point.c_str()),
                      connect_limit, [this](const Bus::Reply &reply) { started(reply, false); });
    }

    void started(const Bus::Reply &reply, bool added) {
        if (!reply) {
            added_ = false;
            fail(wifi_error(reply.error()));
            return;
        }
        auto reader = reply->read();
        if ((added && !reader.read(target_.profile)) || !reader.read(connection_)) {
            fail(wifi_error(WifiProblem::failed, "NetworkManager gave a strange answer"));
            return;
        }
        for (const auto &[path, state, reason] : std::exchange(early_, {})) {
            if (path == connection_) {
                judge(state, reason);
                return;
            }
        }
    }

    void connection_changed(const Message &signal) {
        std::uint32_t state = 0;
        std::uint32_t reason = 0;
        auto reader = signal.read();
        if (!reader.read(state) || !reader.read(reason) ||
            (state != nm::state_activated && state != nm::state_deactivated)) {
            return;
        }
        if (!connection_.empty()) {
            if (signal.path() == connection_) {
                judge(state, reason);
            }
        } else if (early_.size() < 16) {
            early_.emplace_back(signal.path(), state, reason);
        }
    }

    void device_changed(const Message &signal) {
        std::uint32_t state = 0;
        std::uint32_t before = 0;
        std::uint32_t reason = 0;
        auto reader = signal.read();
        if (reader.read(state) && reader.read(before) && reader.read(reason) &&
            state == device_failed) {
            device_reason_ = reason;
        }
    }

    void judge(std::uint32_t state, std::uint32_t reason) {
        if (state == nm::state_activated) {
            finish({});
            return;
        }
        constexpr std::uint32_t no_secrets = 7;
        constexpr std::uint32_t not_found = 53;
        constexpr std::uint32_t user_disconnected = 2;
        constexpr std::uint32_t connection_no_secrets = 9;
        constexpr std::uint32_t connection_timeout = 6;
        if (device_reason_ == no_secrets || reason == connection_no_secrets) {
            fail(password_.empty()
                     ? wifi_error(WifiProblem::password_required, "A password is needed")
                     : wifi_error(WifiProblem::password_rejected, "The password is wrong"));
        } else if (device_reason_ == not_found) {
            fail(wifi_error(WifiProblem::not_found, "The network is out of range"));
        } else if (device_reason_ == 5 || (device_reason_ >= 15 && device_reason_ <= 17)) {
            fail(wifi_error(WifiProblem::no_address, "The network gave no IP address"));
        } else if (reason == user_disconnected) {
            fail(wifi_error(WifiProblem::cancelled, "Disconnected"));
        } else if (reason == connection_timeout) {
            fail(wifi_error(WifiProblem::timed_out, "The network did not answer in time"));
        } else {
            fail(wifi_error(WifiProblem::failed, "Could not connect"));
        }
    }

    void finish(std::expected<void, WifiError> result) {
        const bool known = nm::is_object(target_.profile);
        constexpr std::uint32_t to_disk = 0x1;
        if (result && known && (added_ || changed_)) {
            bus_.run(bus_.method(target_.owner, target_.profile, nm::profile, "Update2")
                         .add("a{sa{sv}}", 0)
                         .add("u", to_disk)
                         .add("a{sv}", 0),
                     Bus::patient, nullptr);
        } else if (!result && known && added_) {
            bus_.run(bus_.method(target_.owner, target_.profile, nm::profile, "Delete"),
                     Bus::patient, nullptr);
        } else if (!result && changed_ && !old_password_.empty()) {
            bus_.run(update(old_password_, to_disk), Bus::patient, nullptr);
        }
        // This destroys the attempt.
        const auto done = std::move(done_);
        done(std::move(result));
    }
    void fail(WifiError error) { finish(std::unexpected(std::move(error))); }

    Bus &bus_;
    Target target_;
    std::string password_;
    // Of the saved profile, before it was changed.
    Message settings_;
    std::string old_password_;
    Done done_;
    Loop::Timer limit_;
    std::string connection_;
    bool added_ = false;
    bool changed_ = false;
    std::uint32_t device_reason_ = 0;
    std::vector<std::tuple<std::string, std::uint32_t, std::uint32_t>> early_;
    Bus::Handle connections_;
    Bus::Handle devices_;
    Bus::Handle call_;
};

const Property WifiNetworks::device_properties[] = {
    property<&Device::type>("DeviceType"),
    property<&Device::state>("State"),
};
const Property WifiNetworks::wireless_properties[] = {
    property<&Device::active_access_point>("ActiveAccessPoint"),
    property<&Device::access_points>("AccessPoints"),
};

WifiNetworks::WifiNetworks(Bus &system, Loop::Duration scan_interval)
    : bus_(system), rebuild_(system.loop(), [this] { rebuild(); }),
      scan_(system.loop(), [this] { scan(); }), scan_interval_(scan_interval) {}

WifiNetworks::~WifiNetworks() = default;

const std::vector<WifiNetwork> &WifiNetworks::networks() {
    read(networks_field);
    return list_;
}

const std::string &WifiNetworks::connecting() {
    read(connecting_field);
    return connecting_;
}

void WifiNetworks::start() {
    service_.emplace(bus_, nm::name, false, [this](const std::string &owner) {
        clear();
        owner_ = owner;
        if (owner.empty()) {
            rebuild();
            return;
        }
        profile_changes_ = bus_.match({.sender = owner,
                                       .path = settings_path,
                                       .below = true,
                                       .interface = nm::profile,
                                       .member = "Updated"},
                                      [this](const Message &signal) {
                                          unread_.emplace_back(signal.path());
                                          read_profiles();
                                      });
        objects_.emplace(
            bus_, owner, "/org/freedesktop",
            [this](std::string_view path, std::string_view interface, Reader *properties,
                   bool all) { receive(path, interface, properties, all); },
            [this](bool) {
                read_profiles();
                // A scan changes dozens of access points one by one.
                if (!rebuild_.running()) {
                    rebuild_.start(50ms);
                }
            });
    });
}

void WifiNetworks::stop() noexcept {
    service_.reset();
    clear();
    rebuild();
}

void WifiNetworks::clear() noexcept {
    objects_.reset();
    profile_changes_.reset();
    question_.reset();
    rebuild_.stop();
    scan_.stop();
    access_points_.clear();
    devices_.clear();
    profiles_.clear();
    unread_.clear();
    owner_.clear();
}

void WifiNetworks::receive(std::string_view path, std::string_view interface, Reader *properties,
                           bool all) {
    if (interface == nm::access_point) {
        const auto found = access_points_.find(path);
        if (!properties) {
            if (found != access_points_.end()) {
                access_points_.erase(found);
            }
        } else if (found != access_points_.end()) {
            read_properties(*properties, nm::access_point_properties, &found->second, all);
        } else if (all && access_points_.size() < max_access_points) {
            read_properties(*properties, nm::access_point_properties,
                            &access_points_[std::string(path)], all);
        }
    } else if (interface == nm::device || interface == nm::wireless) {
        if (properties) {
            read_properties(*properties,
                            interface == nm::device ? std::span(device_properties)
                                                    : std::span(wireless_properties),
                            &devices_[std::string(path)], all);
        } else if (const auto found = devices_.find(path); found != devices_.end()) {
            devices_.erase(found);
        }
    } else if (interface == nm::profile) {
        if (!properties) {
            if (const auto found = profiles_.find(path); found != profiles_.end()) {
                profiles_.erase(found);
            }
        } else if (all && !profiles_.contains(path) && profiles_.size() < limits::list) {
            profiles_[std::string(path)] = {};
            unread_.emplace_back(path);
        }
    }
}

void WifiNetworks::read_profiles() {
    // One after the other, because there can be hundreds.
    while (!question_ && !unread_.empty()) {
        const auto path = std::move(unread_.back());
        unread_.pop_back();
        if (!profiles_.contains(path)) {
            continue;
        }
        question_ = bus_.call(
            bus_.method(owner_, path, nm::profile, "GetSettings"), Bus::patient,
            [this, path](const Bus::Reply &reply) {
                question_.reset();
                if (const auto found = profiles_.find(path); found != profiles_.end() && reply) {
                    auto &profile = found->second;
                    profile = {};
                    auto reader = reply->read();
                    std::string_view type;
                    std::string_view mode = "infrastructure";
                    std::string_view keys;
                    reader.dictionary([&](std::string_view section, Reader &) {
                        reader.dictionary([&](std::string_view key, Reader &) {
                            std::span<const std::uint8_t> ssid;
                            if (section == "connection" && key == "type") {
                                reader.read(type);
                            } else if (section == "connection" && key == "timestamp") {
                                reader.read(profile.used);
                            } else if (section == "802-11-wireless" && key == "mode") {
                                reader.read(mode);
                            } else if (section == "802-11-wireless" && key == "ssid" &&
                                       reader.read(ssid) && ssid.size() <= 32) {
                                profile.ssid.assign(ssid.begin(), ssid.end());
                            } else if (section == security_section && key == "key-mgmt") {
                                reader.read(keys);
                            }
                        });
                    });
                    profile.security = security_of(keys);
                    // Not the hotspots this computer offers itself.
                    profile.wifi = type == "802-11-wireless" && mode == "infrastructure" &&
                                   !profile.ssid.empty();
                }
                if (unread_.empty() && !rebuild_.running()) {
                    rebuild_.start(0ms);
                }
                read_profiles();
            });
    }
}

void WifiNetworks::rebuild() {
    std::map<std::string, WifiNetwork> networks;
    const auto add = [&](const std::string &ssid, WifiSecurity security) -> WifiNetwork & {
        auto id = id_of(ssid, security);
        auto &network = networks[id];
        network.id = std::move(id);
        network.name = ssid;
        network.security = security;
        return network;
    };
    for (const auto &[path, point] : access_points_) {
        // Hidden networks have no name.
        if (point.ssid.empty() || point.ssid.front() == '\0') {
            continue;
        }
        auto &network = add(point.ssid, security_of(point));
        network.in_range = true;
        network.signal = std::max(network.signal, (std::min<int>(point.strength, 100) + 2) / 5 * 5);
        for (const auto &[_, device] : devices_) {
            network.active |=
                device.active_access_point == path && device.state == device_activated;
        }
    }
    for (const auto &[_, profile] : profiles_) {
        if (profile.wifi) {
            add(profile.ssid, profile.security).saved = true;
        }
    }
    std::vector<WifiNetwork> list;
    for (auto &[_, network] : networks) {
        list.push_back(std::move(network));
    }
    std::ranges::sort(list, {}, [](const WifiNetwork &network) {
        return std::tuple(!network.active, !network.in_range, !network.saved, -network.signal,
                          std::string_view(network.name), network.security);
    });
    if (list.size() > limits::list) {
        list.resize(limits::list);
    }
    set_field(*this, networks_field, list_, std::move(list));

    const bool can_scan = std::ranges::any_of(devices_, [](const auto &item) {
        return item.second.type == wifi_device && item.second.state >= device_disconnected;
    });
    if (!can_scan) {
        scan_.stop();
    } else if (!scan_.running()) {
        scan();
    }
}

void WifiNetworks::scan() {
    for (const auto &[path, device] : devices_) {
        if (device.type == wifi_device && device.state >= device_disconnected) {
            // NetworkManager says no if it scanned a moment ago.
            bus_.run(bus_.method(owner_, path, nm::wireless, "RequestScan").add("a{sv}", 0),
                     Bus::patient, nullptr);
        }
    }
    scan_.start(scan_interval_, std::min<Loop::Duration>(scan_interval_ / 3, 5s));
}

void WifiNetworks::set_scan_interval(Loop::Duration every) {
    scan_interval_ = every;
    if (scan_.running()) {
        scan();
    }
}

void WifiNetworks::connect(const std::string &id, std::string password, Done done) {
    cancel();
    Attempt::Target target;
    target.owner = owner_;
    std::uint8_t strength = 0;
    for (const auto &[path, point] : access_points_) {
        if (id_of(point.ssid, security_of(point)) != id ||
            (!target.access_point.empty() && point.strength <= strength)) {
            continue;
        }
        const auto device = std::ranges::find_if(devices_, [&](const auto &item) {
            return std::ranges::contains(item.second.access_points, path);
        });
        if (device != devices_.end()) {
            target.device = device->first;
            target.access_point = path;
            target.security = security_of(point);
            strength = point.strength;
        }
    }
    std::uint64_t used = 0;
    for (const auto &[path, profile] : profiles_) {
        if (profile.wifi && id_of(profile.ssid, profile.security) == id &&
            (target.profile.empty() || profile.used > used)) {
            target.profile = path;
            used = profile.used;
        }
    }
    std::optional<WifiError> error;
    if (target.access_point.empty()) {
        error = wifi_error(WifiProblem::not_found, "The network is out of range");
    } else if (target.profile.empty() && target.security == WifiSecurity::enterprise) {
        error = wifi_error(WifiProblem::failed,
                           "This network needs more than a password. Set it up in a network "
                           "settings program once.");
    } else if (target.profile.empty() && target.security != WifiSecurity::open &&
               password.empty()) {
        error = wifi_error(WifiProblem::password_required, "A password is needed");
    }
    if (error) {
        explicit_bzero(password.data(), password.size());
        answer(std::move(done), std::unexpected(std::move(*error)));
        return;
    }
    set_field(*this, connecting_field, connecting_, id);
    attempt_ = std::make_unique<Attempt>(
        bus_, std::move(target), std::move(password),
        [this, done = std::move(done)](std::expected<void, WifiError> result) {
            attempt_.reset();
            set_field(*this, connecting_field, connecting_, std::string());
            answer(done, std::move(result));
        });
}

void WifiNetworks::answer(Done done, std::expected<void, WifiError> result) {
    // Later, because this may still be inside connect() or cancel(), and a config
    // may connect again as soon as it hears the result.
    if (done) {
        bus_.loop().defer([done = std::move(done), result = std::move(result)] { done(result); });
    }
}

void WifiNetworks::cancel() {
    if (attempt_) {
        attempt_->cancel();
    }
}

void WifiNetworks::forget(const std::string &id, Bus::Done done) {
    if (owner_.empty()) {
        bus_.loop().defer([done = std::move(done)] {
            if (done) {
                done(std::unexpected(
                    BusError{{"NetworkManager is not running"}, SD_BUS_ERROR_SERVICE_UNKNOWN}));
            }
        });
        return;
    }
    std::vector<std::string> paths;
    for (const auto &[path, profile] : profiles_) {
        if (profile.wifi && id_of(profile.ssid, profile.security) == id) {
            paths.push_back(path);
        }
    }
    if (paths.empty()) {
        bus_.loop().defer([done = std::move(done)] {
            if (done) {
                done({});
            }
        });
        return;
    }
    auto result = std::make_shared<std::expected<void, BusError>>();
    // Runs when the last answer has arrived.
    const std::shared_ptr<void> last(nullptr, [result, done = std::move(done)](void *) {
        if (done) {
            done(*result);
        }
    });
    for (const auto &path : paths) {
        bus_.run(bus_.method(owner_, path, nm::profile, "Delete").may_ask(), Bus::patient,
                 [result, last](const std::expected<void, BusError> &answer) {
                     if (!answer) {
                         *result = answer;
                     }
                 });
    }
}

} // namespace minnow
