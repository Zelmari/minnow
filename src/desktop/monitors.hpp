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
    ~MonitorsModule() override;

    // Turns on what a Minnow that has crashed has left off. The config may only do that
    // when somebody returns, and nobody would hear of it.
    static void wake_after_crash(wayland::Connection &connection);

    bool can_sleep() override { return connection_.supports(wayland::Protocol::output_power); }
    bool asleep() override { return power_.asleep(); }
    Result<void> set_asleep(bool value) override;

  protected:
    void start() override {
        support_changed_ =
            connection_.on_support_changed.listen([this] { changed(can_sleep_field); });
    }
    void stop() noexcept override { support_changed_ = {}; }

  private:
    static void remember(bool asleep);

    wayland::Connection &connection_;
    wayland::MonitorPower power_;
    Signal<>::Listener support_changed_;
};

} // namespace minnow::desktop
