#include "wayland/monitor_power.hpp"

#include "wayland/internal.hpp"

#include <algorithm>

namespace minnow::wayland {

struct MonitorPower::Control {
    MonitorPower &owner;
    std::string monitor;
    Owned<zwlr_output_power_v1> object;
};

struct MonitorPower::Events {
    static void failed(Control &control) {
        auto &owner = control.owner;
        const Error error{.message = "The monitor " + control.monitor +
                                     " cannot be turned off, or another program does that"};
        std::erase_if(owner.controls_, [&](const auto &item) { return item.get() == &control; });
        owner.problem_(error);
    }
    static constexpr zwlr_output_power_v1_listener control{
        .mode = ignore<zwlr_output_power_v1 *, std::uint32_t>,
        .failed = Callback<failed>::call,
    };
};

MonitorPower::MonitorPower(Connection &connection, std::function<void(const Error &)> problem)
    : connection_(connection), problem_(std::move(problem)) {}

MonitorPower::~MonitorPower() {
    if (asleep_) {
        static_cast<void>(set_asleep(false));
        connection_.internal().last_words_matter();
    }
}

void MonitorPower::add(const Monitor &monitor) {
    auto *manager = connection_.internal().manager<zwlr_output_power_manager_v1>();
    if (manager == nullptr) {
        return;
    }
    auto control = std::make_unique<Control>(*this, monitor.name);
    control->object.reset(zwlr_output_power_manager_v1_get_output_power(manager, monitor.output));
    zwlr_output_power_v1_add_listener(control->object.get(), &Events::control, control.get());
    zwlr_output_power_v1_set_mode(control->object.get(), asleep_ ? ZWLR_OUTPUT_POWER_V1_MODE_OFF
                                                                 : ZWLR_OUTPUT_POWER_V1_MODE_ON);
    controls_.push_back(std::move(control));
}

// Some monitors unplug themselves when they are turned off, and come back at once. They
// get a second chance. A third could go on all night.
void MonitorPower::monitor_added(const Monitor &monitor) {
    if (!std::ranges::contains(returned_, monitor.name)) {
        returned_.push_back(monitor.name);
        add(monitor);
    }
}

Result<void> MonitorPower::set_asleep(bool asleep) {
    if (asleep && !connection_.supports(Protocol::output_power)) {
        return connection_.internal().missing("Turning monitors off", Protocol::output_power);
    }
    if (asleep && asleep_) {
        return {};
    }
    asleep_ = asleep;
    controls_.clear();
    returned_.clear();
    added_ = {};
    removed_ = {};
    for (const auto &monitor : connection_.monitors()) {
        add(*monitor);
    }
    if (asleep) {
        added_ = connection_.on_monitor_added.listen(
            [this](const Monitor &monitor) { monitor_added(monitor); });
        removed_ = connection_.on_monitor_removed.listen([this](const Monitor &monitor) {
            std::erase_if(controls_,
                          [&](const auto &control) { return control->monitor == monitor.name; });
        });
    } else {
        controls_.clear();
    }
    return {};
}

} // namespace minnow::wayland
