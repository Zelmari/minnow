#include "service/lock_module.hpp"

#include "service/module.hpp"
#include "service/power.hpp"
#include "service/session_requests.hpp"

#include <optional>
#include <utility>

namespace minnow {
namespace {

using Problem = api::LockProblem;

Problem kind_of(const ScreenLock::Failure &failure) {
    switch (failure.kind) {
    case ScreenLock::Failure::Kind::refused:
        return Problem::refused;
    case ScreenLock::Failure::Kind::unsupported:
        return Problem::unsupported;
    case ScreenLock::Failure::Kind::missing:
        return Problem::missing;
    case ScreenLock::Failure::Kind::timed_out:
        return Problem::timed_out;
    case ScreenLock::Failure::Kind::failed:
        return Problem::failed;
    }
    std::unreachable();
}

class LockModule final : public api::Lock {
  public:
    LockModule(Loop &loop, ScreenLock::Options options)
        : loop_(loop), problem_(options.problem), screen_(loop, std::move(options)) {}

    bool available() override { return screen_.available(); }
    bool locked() override { return screen_.locked(); }
    void lock(Hear<Problem> on_done) override {
        screen_.lock(unlock_on_request_, report(std::move(on_done), kind_of));
    }

    bool before_sleep() override { return sleep_.has_value(); }
    Result<void> set_before_sleep(bool value) override {
        if (value == sleep_.has_value()) {
            return {};
        }
        if (value) {
            sleep_.emplace(
                system_bus(),
                [this](SleepWatch::Delay delay) { lock_before_sleep(std::move(delay)); },
                // logind has not waited, or the computer did not sleep.
                [this] { delay_.reset(); },
                [this](std::string_view why) {
                    problem_("The computer may sleep before the screen is locked: " +
                             std::string(why));
                });
        } else {
            sleep_.reset();
            delay_.reset();
            leave_bus();
        }
        changed(before_sleep_field);
        return {};
    }

    bool lock_on_request() override { return lock_on_request_; }
    Result<void> set_lock_on_request(bool value) override {
        if (std::exchange(lock_on_request_, value) != value) {
            changed(lock_on_request_field);
            listen();
        }
        return {};
    }
    bool unlock_on_request() override { return unlock_on_request_; }
    Result<void> set_unlock_on_request(bool value) override {
        if (std::exchange(unlock_on_request_, value) != value) {
            changed(unlock_on_request_field);
            listen();
        }
        return {};
    }

  protected:
    void start() override {}
    void stop() noexcept override {}

  private:
    void lock_before_sleep(SleepWatch::Delay delay) {
        delay_ = std::move(delay);
        screen_.lock(unlock_on_request_, [this, alive = std::weak_ptr(alive_)](const auto &result) {
            if (alive.expired()) {
                return;
            }
            delay_.reset(); // now the computer may sleep
            if (!result) {
                problem_("Minnow could not lock the screen before sleep: " +
                         result.error().message);
            }
        });
    }

    void listen() {
        if (!lock_on_request_ && !unlock_on_request_) {
            requests_.reset();
            leave_bus();
        } else if (!requests_) {
            requests_.emplace(system_bus(),
                              SessionRequests::Events{.lock =
                                                          [this] {
                                                              if (lock_on_request_) {
                                                                  screen_.lock(unlock_on_request_,
                                                                               nullptr);
                                                              }
                                                          },
                                                      .unlock =
                                                          [this] {
                                                              if (unlock_on_request_) {
                                                                  screen_.unlock();
                                                              }
                                                          },
                                                      .problem = problem_});
        }
    }

    Bus &system_bus() {
        if (!bus_) {
            bus_ = Bus::shared(loop_, Bus::Kind::system);
        }
        return *bus_;
    }
    void leave_bus() {
        if (!sleep_ && !requests_) {
            // Later, because this can be a call from the bus.
            loop_.defer([bus = std::exchange(bus_, nullptr)] {});
        }
    }

    Loop &loop_;
    std::function<void(std::string_view)> problem_;
    ScreenLock screen_;
    std::shared_ptr<Bus> bus_; // null unless a config wants something from logind
    std::optional<SleepWatch> sleep_;
    std::optional<SessionRequests> requests_;
    SleepWatch::Delay delay_; // held until the desktop is hidden
    std::shared_ptr<bool> alive_ = std::make_shared<bool>();
    bool lock_on_request_ = false;
    bool unlock_on_request_ = false;
};

} // namespace

std::unique_ptr<api::Lock> make_lock_module(Loop &loop, ScreenLock::Options options) {
    return std::make_unique<LockModule>(loop, std::move(options));
}

} // namespace minnow
