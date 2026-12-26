#include "wayland/idle.hpp"

#include "wayland/internal.hpp"
#include "wayland/seat.hpp"

#include <algorithm>

namespace minnow::wayland {

struct IdleWatch::Events {
    static void change(IdleWatch &self, bool idle) {
        self.idle_ = idle;
        // The callback may destroy the watch.
        const auto callback = self.changed_;
        callback(idle);
    }
    static void idled(IdleWatch &self) { change(self, true); }
    static void resumed(IdleWatch &self) { change(self, false); }

    static constexpr ext_idle_notification_v1_listener notification{
        .idled = Callback<idled>::call,
        .resumed = Callback<resumed>::call,
    };
};

IdleWatch::~IdleWatch() = default;

Result<std::unique_ptr<IdleWatch>> IdleWatch::create(Connection &connection, Options options,
                                                     std::function<void(bool)> changed) {
    auto &internal = connection.internal();
    auto *notifier = internal.manager<ext_idle_notifier_v1>();
    if (notifier == nullptr) {
        return internal.missing("Noticing when the computer is idle", Protocol::idle_notify);
    }
    if (internal.seats.empty()) {
        return failure("Noticing when the computer is idle needs an input device");
    }
    std::unique_ptr<IdleWatch> result(new IdleWatch(std::move(changed)));
    const auto after = static_cast<std::uint32_t>(
        std::clamp<std::int64_t>(options.after.count(), 0, std::int64_t{UINT32_MAX}));
    auto *seat = internal.seats.front()->object();
    const bool input_only = options.ignore_inhibitors &&
                            ext_idle_notifier_v1_get_version(notifier) >=
                                EXT_IDLE_NOTIFIER_V1_GET_INPUT_IDLE_NOTIFICATION_SINCE_VERSION;
    result->notification_.reset(
        input_only ? ext_idle_notifier_v1_get_input_idle_notification(notifier, after, seat)
                   : ext_idle_notifier_v1_get_idle_notification(notifier, after, seat));
    ext_idle_notification_v1_add_listener(result->notification_.get(), &Events::notification,
                                          result.get());
    return result;
}

} // namespace minnow::wayland
