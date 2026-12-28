#pragma once

#include "base/reactive.hpp"
#include "service/bus_properties.hpp"

#include <array>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace minnow {

enum class PowerAction : std::uint8_t { suspend, hibernate, reboot, shut_down };
enum class Permission : std::uint8_t { no, yes, password };
std::string_view to_string(Permission permission) noexcept;

// Suspends, restarts and shuts down through logind.
class Power final : public Service {
  public:
    explicit Power(Bus &system) : bus_(system) {}

    enum : Field { allowed_field, lid_field = allowed_field + 4 };
    // Whether the computer can do that and the user may. A password means that
    // the system will ask for one.
    Permission allowed(PowerAction action);
    bool lid_closed();

    // These work whether the service is in use or not.
    void run(PowerAction action, Bus::Done done);
    // Ends the session of the user, with everything in it.
    void log_out(Bus::Done done);

  private:
    struct Manager {
        bool lid_closed = false;
        static const Property properties[];
    };

    void start() override;
    void stop() noexcept override;
    void clear() noexcept;
    void ask();

    Bus &bus_;
    std::array<Permission, 4> allowed_{};
    bool lid_closed_ = false;
    Manager raw_;
    std::optional<NameWatch> service_;
    std::optional<Mirror> manager_;
    std::array<Bus::Handle, 4> questions_;
    Bus::Handle wake_;
};

// Hears that the computer is about to sleep, in time to do something first.
class SleepWatch {
  public:
    // Sleep waits until every copy is gone, but usually no longer than 5 seconds.
    using Delay = std::shared_ptr<const Fd>;

    // problem: why sleep does not wait, or nobody hears of it.
    SleepWatch(Bus &system, std::function<void(Delay delay)> before, std::function<void()> after,
               std::function<void(std::string_view)> problem = {});

  private:
    void take_delay();

    Bus &bus_;
    std::function<void(Delay)> before_;
    std::function<void()> after_;
    std::function<void(std::string_view)> problem_;
    bool seen_ = false; // logind
    Delay delay_;
    Bus::Handle question_;
    Bus::Handle signals_;
    std::optional<NameWatch> service_;
};

// How the computer trades speed for power, from power-profiles-daemon.
class PowerProfiles final : public Service {
  public:
    explicit PowerProfiles(Bus &system) : bus_(system) {}

    enum : Field { available_field, active_field, profiles_field, slowed_field };
    bool available();
    // Usually "power-saver", "balanced" or "performance". Empty if unknown.
    const std::string &active();
    const std::vector<std::string> &profiles();
    // Why performance is reduced, such as "high-operating-temperature", or empty.
    const std::string &slowed();

    // The active profile changes once the service says so.
    void choose(const std::string &profile, Bus::Done done);

  private:
    struct Values {
        std::string active;
        std::vector<std::string> profiles;
        std::string slowed;
        static const Property properties[];
    };

    void start() override;
    void stop() noexcept override;
    void show(bool available, Values next);

    Bus &bus_;
    bool available_ = false;
    Values values_;
    Values raw_;
    std::optional<NameWatch> service_;
    std::optional<Mirror> mirror_;
};

} // namespace minnow
