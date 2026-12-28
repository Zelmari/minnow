#pragma once

#include "base/reactive.hpp"
#include "service/network_manager.hpp"

#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace minnow {

enum class WifiSecurity : std::uint8_t { open, wep, personal, enterprise };
std::string_view to_string(WifiSecurity security) noexcept;

struct WifiNetwork {
    // Stays the same for a name and its kind of security.
    std::string id;
    std::string name;
    // Percent, in steps of 5. Several access points count as the strongest one.
    int signal = 0;
    WifiSecurity security = WifiSecurity::open;
    // NetworkManager knows the password.
    bool saved = false;
    // Saved networks are listed even when they are too far away.
    bool in_range = false;
    bool active = false;
    bool operator==(const WifiNetwork &) const = default;
};

enum class WifiProblem : std::uint8_t {
    password_required,
    password_rejected,
    timed_out,
    not_found,
    no_address,
    denied,
    cancelled,
    unavailable,
    failed
};
std::string_view to_string(WifiProblem problem) noexcept;
WifiProblem wifi_problem(const BusError &error) noexcept;

struct WifiError : Error {
    WifiProblem problem = WifiProblem::failed;
};

// The Wi-Fi networks around, from NetworkManager. While someone reads them, it
// scans again and again and follows every access point, so this is for a list
// that is open. Connecting works on its own and goes on when the list closes.
class WifiNetworks final : public Service {
  public:
    // How long to wait between two scans while somebody reads the list.
    WifiNetworks(Bus &system, Loop::Duration scan_interval);
    ~WifiNetworks() override;

    enum : Field { networks_field, connecting_field };
    // Active first, then saved, then the strongest.
    const std::vector<WifiNetwork> &networks();
    // The id of the network that connect() is working on, or empty.
    const std::string &connecting();

    // Runs exactly once, never during connect() or cancel().
    using Done = std::function<void(std::expected<void, WifiError>)>;
    // Give a password if the network needs one that is not saved yet, or a new
    // one. A password that does not work is not saved. Only one network can be
    // connected at a time; the attempt before is cancelled.
    void connect(const std::string &id, std::string password, Done done);
    void cancel();
    // Deletes everything NetworkManager saved about a network.
    void forget(const std::string &id, Bus::Done done);

    void set_scan_interval(Loop::Duration every);
    static constexpr Loop::Duration connect_limit = std::chrono::seconds(90);

  private:
    class Attempt;
    struct Device {
        std::uint32_t type = 0;
        std::uint32_t state = 0;
        std::string active_access_point;
        std::vector<std::string> access_points;
    };
    struct Profile {
        std::string ssid;
        WifiSecurity security = WifiSecurity::open;
        bool wifi = false;
        std::uint64_t used = 0;
    };
    static const Property device_properties[];
    static const Property wireless_properties[];

    void answer(Done done, std::expected<void, WifiError> result);
    void start() override;
    void stop() noexcept override;
    void clear() noexcept;
    void receive(std::string_view path, std::string_view interface, Reader *properties, bool all);
    void read_profiles();
    void rebuild();
    void scan();

    Bus &bus_;
    std::vector<WifiNetwork> list_;
    std::string connecting_;
    std::string owner_;
    std::optional<NameWatch> service_;
    std::optional<ObjectList> objects_;
    Bus::Handle profile_changes_;
    Bus::Handle question_;
    std::map<std::string, network_manager::AccessPoint, std::less<>> access_points_;
    std::map<std::string, Device, std::less<>> devices_;
    std::map<std::string, Profile, std::less<>> profiles_;
    // Profiles whose settings must be read.
    std::vector<std::string> unread_;
    Loop::Timer rebuild_;
    Loop::Timer scan_;
    Loop::Duration scan_interval_;
    std::unique_ptr<Attempt> attempt_;
};

} // namespace minnow
