#include "desktop/monitors.hpp"

#include "base/fd.hpp"
#include "base/session.hpp"

#include <fcntl.h>
#include <unistd.h>

namespace minnow::desktop {
namespace {

// Exists while the monitors are off. It stays after a crash.
constexpr const char *mark = ".asleep";

} // namespace

MonitorsModule::~MonitorsModule() {
    // Without a connection, nobody can turn them on now.
    if (power_.asleep() && connection_.display() != nullptr) {
        remember(false);
    }
}

Result<void> MonitorsModule::set_asleep(bool value) {
    const bool before = power_.asleep();
    auto result = power_.set_asleep(value);
    if (power_.asleep() != before) {
        remember(!before);
        changed(asleep_field);
    }
    return result;
}

void MonitorsModule::remember(bool asleep) {
    const auto file = display_file(mark);
    if (!file) {
        return;
    }
    if (asleep) {
        const Fd created(open(file->c_str(), O_WRONLY | O_CREAT | O_CLOEXEC, 0600));
    } else {
        unlink(file->c_str());
    }
}

void MonitorsModule::wake_after_crash(wayland::Connection &connection) {
    if (const auto file = display_file(mark); file && unlink(file->c_str()) == 0) {
        static_cast<void>(wayland::MonitorPower(connection, {}).set_asleep(false));
    }
}

} // namespace minnow::desktop
