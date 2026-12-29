#include "desktop/idle.hpp"

#include <algorithm>
#include <utility>

namespace minnow::desktop {

// Exists until the part of the config that made it goes away.
class IdleModule::Watch final : public api::IdleWatch {
  public:
    Watch(IdleModule &module, std::int64_t id, Timer &timer, const api::IdleWatchOptions &options)
        : id_(id), timer_(&timer), on_idle_(options.on_idle.value_or(nullptr)),
          on_return_(options.on_return.value_or(nullptr)), module_(module), idle_(timer.idle) {}

    std::int64_t id() const noexcept { return id_; }
    Timer *timer() const noexcept { return timer_; }

    bool idle() override { return idle_; }
    void stop() override {
        module_.leave(*this);
        set(false);
    }

    void set(bool idle) {
        if (std::exchange(idle_, idle) != idle) {
            changed(idle_field);
        }
    }
    void tell() const {
        // It may destroy this.
        if (const auto callback = idle_ ? on_idle_ : on_return_) {
            callback();
        }
    }
    void forget_timer() noexcept { timer_ = nullptr; }

    void belong_to(Scope &scope) override {
        if (!std::exchange(tied_, true)) {
            scope.add<Tie>(*this);
        }
    }

  private:
    // Lies in the scope and goes away with it. The watch may be gone before.
    class Tie final : public Owned {
      public:
        explicit Tie(Watch &watch) : watch_(&watch) {}
        ~Tie() override { end(); }

      private:
        void retire() noexcept override { end(); }
        void end() noexcept {
            if (auto *watch = static_cast<Watch *>(watch_.get())) {
                watch->module_.remove(*watch);
            }
        }
        Object::Handle watch_;
    };

    std::int64_t id_;
    Timer *timer_; // null once it was stopped
    std::function<void()> on_idle_, on_return_;
    IdleModule &module_;
    bool idle_;
    bool tied_ = false;
};

IdleModule::IdleModule(wayland::Connection &connection) : connection_(connection) {}

IdleModule::~IdleModule() = default;

void IdleModule::start() {
    support_changed_ = connection_.on_support_changed.listen([this] { changed(available_field); });
}

Result<void> IdleModule::set_keep_awake(bool value) {
    if (value == (keep_awake_ != nullptr)) {
        return {};
    }
    if (value) {
        auto created = wayland::KeepAwake::create(connection_);
        if (!created) {
            return std::unexpected(std::move(created.error()));
        }
        keep_awake_ = std::move(*created);
    } else {
        keep_awake_.reset();
    }
    changed(keep_awake_field);
    return {};
}

Result<api::IdleWatch *> IdleModule::watch(const api::IdleWatchOptions &options) {
    if (!available()) {
        return failure("Noticing when nobody uses the computer needs the Wayland protocol "
                       "ext_idle_notifier_v1, which this compositor lacks. Look at "
                       "idle.available first");
    }
    const auto after =
        std::chrono::round<std::chrono::milliseconds>(std::chrono::duration<double>(options.after));
    watches_.push_back(std::make_unique<Watch>(*this, ++last_id_,
                                               timer(after, options.ignore_keep_awake), options));
    return watches_.back().get();
}

IdleModule::Timer &IdleModule::timer(std::chrono::milliseconds after, bool ignore_keep_awake) {
    for (const auto &timer : timers_) {
        if (timer->after == after && timer->ignore_keep_awake == ignore_keep_awake) {
            return *timer;
        }
    }
    if (timers_.empty()) {
        global_added_ =
            connection_.on_global_added.listen([this](const auto &) { start_missing(); });
        global_removed_ = connection_.on_global_removed.listen([this](const auto &global) {
            if (global.interface == "wl_seat" || global.interface == "ext_idle_notifier_v1") {
                start_again();
            }
        });
    }
    timers_.push_back(std::make_unique<Timer>(after, ignore_keep_awake));
    start(*timers_.back());
    return *timers_.back();
}

void IdleModule::start(Timer &timer) {
    auto created = wayland::IdleWatch::create(
        connection_, {.after = timer.after, .ignore_inhibitors = timer.ignore_keep_awake},
        [this, &timer](bool idle) { change(timer, idle); });
    // Otherwise there is no input device yet.
    if (created) {
        timer.notification = std::move(*created);
    }
}

void IdleModule::start_missing() {
    for (const auto &timer : timers_) {
        if (!timer->notification) {
            start(*timer);
        }
    }
}

void IdleModule::start_again() {
    // Nobody would tell when the user returns to a device that is gone. Better a
    // monitor that is on too early than one that stays off.
    std::vector<Timer *> idle;
    for (const auto &timer : timers_) {
        timer->notification.reset();
        if (timer->idle) {
            idle.push_back(timer.get());
        }
    }
    start_missing();
    for (auto *timer : idle) {
        if (std::ranges::contains(timers_, timer, [](const auto &item) { return item.get(); })) {
            change(*timer, false);
        }
    }
}

void IdleModule::change(Timer &timer, bool idle) {
    if (std::exchange(timer.idle, idle) == idle) {
        return;
    }
    std::vector<std::int64_t> concerned;
    for (const auto &watch : watches_) {
        if (watch->timer() == &timer) {
            watch->set(idle);
            concerned.push_back(watch->id());
        }
    }
    // Each of these may stop any watch, and with the last one the timer goes.
    for (const auto id : concerned) {
        if (const auto *watch = find(id); watch && watch->timer()) {
            watch->tell();
        }
    }
}

IdleModule::Watch *IdleModule::find(std::int64_t id) const noexcept {
    const auto found = std::ranges::lower_bound(watches_, id, {}, &Watch::id);
    return found != watches_.end() && (*found)->id() == id ? found->get() : nullptr;
}

void IdleModule::leave(Watch &watch) noexcept {
    const auto *timer = watch.timer();
    watch.forget_timer();
    if (std::ranges::contains(watches_, timer, &Watch::timer)) {
        return;
    }
    std::erase_if(timers_, [&](const auto &item) { return item.get() == timer; });
    if (timers_.empty()) {
        global_added_ = {};
        global_removed_ = {};
    }
}

void IdleModule::remove(Watch &watch) noexcept {
    if (watch.timer()) {
        leave(watch);
    }
    std::erase_if(watches_, [&](const auto &item) { return item.get() == &watch; });
}

} // namespace minnow::desktop
