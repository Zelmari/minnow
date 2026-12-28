#include "api/power.hpp"
#include "service/module.hpp"
#include "service/power.hpp"

namespace minnow {
namespace {

std::optional<std::string> text(const std::string &value) {
    return value.empty() ? std::nullopt : std::optional(value);
}

using Problem = api::PowerProblem;

Problem kind_of(const BusError &error) {
    // logind says so while another request is under way, or if a program wants
    // the computer to stay on.
    const bool busy = error.name.ends_with(".OperationInProgress") ||
                      error.name.ends_with(".BlockedByInhibitorLock");
    return error.denied()                               ? Problem::denied
           : busy                                       ? Problem::busy
           : error.timed_out()                          ? Problem::timed_out
           : error.unavailable() || error.unsupported() ? Problem::unavailable
                                                        : Problem::failed;
}

class PowerModule final : OnBus, public api::Power {
  public:
    explicit PowerModule(Loop &loop)
        : OnBus{Bus::shared(loop, Bus::Kind::system)}, power_(*bus), profiles_(*bus) {}

    bool can_suspend() override { return can(PowerAction::suspend); }
    bool can_hibernate() override { return can(PowerAction::hibernate); }
    bool can_restart() override { return can(PowerAction::reboot); }
    bool can_shut_down() override { return can(PowerAction::shut_down); }
    bool lid_closed() override { return power_.lid_closed(); }
    std::vector<std::string> profiles() override { return profiles_.profiles(); }
    std::optional<std::string> profile() override { return text(profiles_.active()); }
    Result<void> set_profile(std::string_view value) override {
        profiles_.choose(std::string(value), nullptr);
        return {};
    }
    std::optional<std::string> slowed() override { return text(profiles_.slowed()); }

    void suspend(Hear<Problem> on_done) override {
        power_.run(PowerAction::suspend, report(std::move(on_done), kind_of));
    }
    void hibernate(Hear<Problem> on_done) override {
        power_.run(PowerAction::hibernate, report(std::move(on_done), kind_of));
    }
    void restart(Hear<Problem> on_done) override {
        power_.run(PowerAction::reboot, report(std::move(on_done), kind_of));
    }
    void shut_down(Hear<Problem> on_done) override {
        power_.run(PowerAction::shut_down, report(std::move(on_done), kind_of));
    }
    void log_out(Hear<Problem> on_done) override {
        power_.log_out(report(std::move(on_done), kind_of));
    }

  protected:
    void start() override {
        // Sleep waits while the handlers run, and no longer.
        sleep_.emplace(
            *bus, [this](const SleepWatch::Delay &) { on_sleep.emit(); },
            [this] { on_wake.emit(); });
    }
    void stop() noexcept override { sleep_.reset(); }

  private:
    bool can(PowerAction action) { return power_.allowed(action) != Permission::no; }

    minnow::Power power_;
    PowerProfiles profiles_;
    std::optional<SleepWatch> sleep_;
};

} // namespace

std::unique_ptr<api::Power> api::Power::create(Loop &loop) {
    return std::make_unique<PowerModule>(loop);
}

} // namespace minnow
