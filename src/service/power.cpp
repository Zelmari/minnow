#include "service/power.hpp"

#include "service/set_field.hpp"

namespace minnow {

namespace {

constexpr const char *login_name = "org.freedesktop.login1";
constexpr const char *login_path = "/org/freedesktop/login1";
constexpr const char *login_interface = "org.freedesktop.login1.Manager";
constexpr const char *profiles_name = "org.freedesktop.UPower.PowerProfiles";
constexpr const char *profiles_path = "/org/freedesktop/UPower/PowerProfiles";

// Arrays rather than pointers, which the loader would have to fill in.
struct ActionNames {
    char can[16];
    char run[16];
};
constexpr std::array<ActionNames, 4> actions = {{{"CanSuspend", "Suspend"},
                                                 {"CanHibernate", "Hibernate"},
                                                 {"CanReboot", "Reboot"},
                                                 {"CanPowerOff", "PowerOff"}}};

Permission permission(std::string_view answer) {
    if (answer == "yes") {
        return Permission::yes;
    }
    // Also "challenge-inhibitor-blocked": another program objects.
    return answer.starts_with("challenge") ? Permission::password : Permission::no;
}

bool read_profiles(Reader *value, void *object) {
    auto &profiles = *static_cast<std::vector<std::string> *>(object);
    std::vector<std::string> next;
    if (value) {
        value->array([&](Reader &) {
            value->dictionary([&](std::string_view key, Reader &) {
                std::string name;
                if (key == "Profile" && value->read(name) && next.size() < 16) {
                    next.push_back(cut(name, limits::name));
                }
            });
        });
    }
    if (next == profiles) {
        return false;
    }
    profiles = std::move(next);
    return true;
}

} // namespace

std::string_view to_string(Permission permission) noexcept {
    constexpr std::array<std::string_view, 3> names = {"no", "yes", "password"};
    return names.at(static_cast<std::size_t>(permission));
}

const Property Power::Manager::properties[] = {property<&Manager::lid_closed>("LidClosed")};

Permission Power::allowed(PowerAction action) {
    const auto index = static_cast<std::size_t>(action);
    read(allowed_field + static_cast<Field>(index));
    return allowed_.at(index);
}

bool Power::lid_closed() {
    read(lid_field);
    return lid_closed_;
}

void Power::start() {
    service_.emplace(bus_, login_name, false, [this](const std::string &owner) {
        clear();
        if (owner.empty()) {
            return;
        }
        manager_.emplace(bus_, Mirror::Target{owner, login_path, login_interface},
                         Manager::properties, &raw_,
                         [this] { set_field(*this, lid_field, lid_closed_, raw_.lid_closed); });
        // What is possible may have changed during sleep.
        wake_ = bus_.match({.sender = owner,
                            .path = login_path,
                            .interface = login_interface,
                            .member = "PrepareForSleep"},
                           [this](const Message &signal) {
                               if (bool begins = true; signal.read().read(begins) && !begins) {
                                   ask();
                               }
                           });
        ask();
    });
}

void Power::stop() noexcept {
    service_.reset();
    clear();
}

void Power::clear() noexcept {
    manager_.reset();
    wake_.reset();
    raw_ = {};
    questions_ = {};
    for (std::size_t i = 0; i < allowed_.size(); ++i) {
        set_field(*this, allowed_field + static_cast<Field>(i), allowed_[i], Permission::no);
    }
    set_field(*this, lid_field, lid_closed_, false);
}

void Power::ask() {
    for (std::size_t i = 0; i < actions.size(); ++i) {
        questions_[i] =
            bus_.call(bus_.method(login_name, login_path, login_interface, actions[i].can),
                      Bus::patient, [this, i](const Bus::Reply &reply) {
                          std::string_view answer;
                          if (reply) {
                              reply->read().read(answer);
                          }
                          set_field(*this, allowed_field + static_cast<Field>(i), allowed_[i],
                                    permission(answer));
                      });
    }
}

void Power::run(PowerAction action, Bus::Done done) {
    // The user may need time to type a password.
    bus_.run(bus_.method(login_name, login_path, login_interface,
                         actions.at(static_cast<std::size_t>(action)).run)
                 .add("b", 1)
                 .may_ask(),
             std::chrono::minutes(2), std::move(done));
}

void Power::log_out(Bus::Done done) {
    // "auto" also finds the session when Minnow runs as a user service.
    bus_.run(bus_.method(login_name, login_path, login_interface, "TerminateSession")
                 .add("s", "auto")
                 .may_ask(),
             std::chrono::minutes(2), std::move(done));
}

SleepWatch::SleepWatch(Bus &system, std::function<void(Delay)> before, std::function<void()> after,
                       std::function<void(std::string_view)> problem)
    : bus_(system), before_(std::move(before)), after_(std::move(after)),
      problem_(std::move(problem)) {
    service_.emplace(bus_, login_name, false, [this](const std::string &owner) {
        delay_.reset();
        question_.reset();
        signals_.reset();
        if (owner.empty()) {
            if (problem_ && !seen_) {
                problem_("logind is not running");
            }
            return;
        }
        seen_ = true;
        signals_ = bus_.match({.sender = owner,
                               .path = login_path,
                               .interface = login_interface,
                               .member = "PrepareForSleep"},
                              [this](const Message &signal) {
                                  bool begins = false;
                                  if (!signal.read().read(begins)) {
                                      return;
                                  }
                                  if (begins) {
                                      question_.reset();
                                      before_(std::exchange(delay_, nullptr));
                                  } else {
                                      take_delay();
                                      after_();
                                  }
                              });
        take_delay();
    });
}

void SleepWatch::take_delay() {
    question_ = bus_.call(bus_.method(login_name, login_path, login_interface, "Inhibit")
                              .add("ssss", "sleep", "Minnow", "Preparing for sleep", "delay"),
                          Bus::patient, [this](const Bus::Reply &reply) {
                              Fd fd;
                              if (reply && reply->read().read(fd)) {
                                  delay_ = std::make_shared<const Fd>(std::move(fd));
                              } else if (problem_) {
                                  problem_(reply ? "logind gave no answer that helps"
                                                 : reply.error().message);
                              }
                          });
}

const Property PowerProfiles::Values::properties[] = {
    property<&Values::active>("ActiveProfile"),
    {"Profiles",
     [](Reader *value, void *object) {
         return read_profiles(value, &static_cast<Values *>(object)->profiles);
     }},
    property<&Values::slowed>("PerformanceDegraded"),
};

bool PowerProfiles::available() {
    read(available_field);
    return available_;
}

const std::string &PowerProfiles::active() {
    read(active_field);
    return values_.active;
}

const std::vector<std::string> &PowerProfiles::profiles() {
    read(profiles_field);
    return values_.profiles;
}

const std::string &PowerProfiles::slowed() {
    read(slowed_field);
    return values_.slowed;
}

void PowerProfiles::start() {
    // Reading must not start it, because that would stop TLP and others like it.
    service_.emplace(bus_, profiles_name, false, [this](const std::string &owner) {
        mirror_.reset();
        raw_ = {};
        if (owner.empty()) {
            show(false, {});
            return;
        }
        mirror_.emplace(bus_, Mirror::Target{owner, profiles_path, profiles_name},
                        Values::properties, &raw_, [this] { show(mirror_->loaded(), raw_); });
    });
}

void PowerProfiles::stop() noexcept {
    service_.reset();
    mirror_.reset();
    raw_ = {};
    show(false, {});
}

void PowerProfiles::show(bool available, Values next) {
    set_field(*this, available_field, available_, available);
    set_field(*this, active_field, values_.active, std::move(next.active));
    set_field(*this, profiles_field, values_.profiles, std::move(next.profiles));
    set_field(*this, slowed_field, values_.slowed, std::move(next.slowed));
}

void PowerProfiles::choose(const std::string &profile, Bus::Done done) {
    bus_.run(set_property(bus_, {profiles_name, profiles_path, profiles_name}, "ActiveProfile")
                 .add("v", "s", profile.c_str())
                 .may_ask()
                 .may_start(),
             std::chrono::minutes(2), std::move(done));
}

} // namespace minnow
