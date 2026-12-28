#pragma once

#include "api/monitors.hpp"
#include "wayland/connection.hpp"
#include "wayland/monitor_power.hpp"

#include <functional>

namespace minnow::desktop {

// Turns the monitors off, as minnow.monitors. The connection must outlive it.
class MonitorsModule final : public api::Monitors {
  public:
    MonitorsModule(wayland::Connection &connection, std::function<void(const Error &)> problem)
        : connection_(connection), power_(connection, std::move(problem)) {}

    bool can_sleep() override { return connection_.supports(wayland::Protocol::output_power); }
    bool asleep() override { return power_.asleep(); }
    Result<void> set_asleep(bool value) override {
        const bool before = power_.asleep();
        auto result = power_.set_asleep(value);
        if (power_.asleep() != before) {
            changed(asleep_field);
        }
        return result;
    }

  protected:
    void start() override {
        support_changed_ =
            connection_.on_support_changed.listen([this] { changed(can_sleep_field); });
    }
    void stop() noexcept override { support_changed_ = {}; }

  private:
    wayland::Connection &connection_;
    wayland::MonitorPower power_;
    Signal<>::Listener support_changed_;
};

} // namespace minnow::desktop
