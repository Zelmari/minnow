#include "api/system.hpp"
#include "service/set_field.hpp"
#include "service/system.hpp"

#include <algorithm>

namespace minnow {
namespace {

using namespace std::chrono_literals;

class SystemModule final : public api::System {
  public:
    explicit SystemModule(Loop &loop) : system_(loop) {}

    double interval() override { return seconds_; }
    Result<void> set_interval(double value) override {
        set_field(*this, interval_field, seconds_, value);
        return {};
    }

    std::optional<double> cpu_percent() override { return number(system_.cpu(every(2s))); }
    std::vector<double> cpu_cores() override {
        const auto &cores = system_.cores(every(2s));
        return {cores.begin(), cores.end()};
    }
    std::optional<double> cpu_temperature() override {
        return number(system_.temperature(every(2s)));
    }
    std::optional<double> gpu_percent() override { return number(system_.gpu(every(2s))); }
    std::vector<double> load() override {
        const auto &load = system_.load(every(5s));
        return {load.begin(), load.end()};
    }

    double memory_percent() override { return system_.memory_percent(every(5s)); }
    double memory_used() override { return size(system_.memory(every(5s)).used); }
    double memory_total() override { return size(system_.memory(every(5s)).total); }
    double swap_percent() override { return system_.swap_percent(every(5s)); }
    double swap_used() override { return size(system_.swap(every(5s)).used); }
    double swap_total() override { return size(system_.swap(every(5s)).total); }
    double uptime() override {
        return static_cast<double>(
            system_.uptime(std::max<Loop::Duration>(every(1min), 1min)).count());
    }

    std::optional<double> download() override {
        const auto traffic = system_.traffic(every(2s));
        return traffic ? std::optional(size(traffic->down)) : std::nullopt;
    }
    std::optional<double> upload() override {
        const auto traffic = system_.traffic(every(2s));
        return traffic ? std::optional(size(traffic->up)) : std::nullopt;
    }
    std::vector<api::NetworkInterface> interfaces() override {
        std::vector<api::NetworkInterface> result;
        for (const auto &item : system_.interfaces(every(2s))) {
            result.push_back({.name = item.name,
                              .download = size(item.traffic.down),
                              .upload = size(item.traffic.up)});
        }
        return result;
    }
    std::vector<api::Disk> disks() override {
        std::vector<api::Disk> result;
        for (const auto &disk : system_.disks(std::max<Loop::Duration>(every(1min), 1min))) {
            result.push_back({.folder = disk.folder,
                              .device = disk.device,
                              .file_system = disk.file_system,
                              .total = size(disk.total),
                              .used = size(disk.used),
                              .available = size(disk.available),
                              .percent = static_cast<double>(disk.percent)});
        }
        return result;
    }
    std::vector<api::Sensor> sensors() override {
        std::vector<api::Sensor> result;
        for (const auto &sensor : system_.sensors(std::max<Loop::Duration>(every(10s), 10s))) {
            result.push_back(
                {.chip = sensor.chip, .label = sensor.label, .temperature = sensor.celsius});
        }
        return result;
    }

  protected:
    void start() override {}
    void stop() noexcept override {}

  private:
    // What the config asked for, or else what suits the value.
    Loop::Duration every(Loop::Duration usual) {
        read(interval_field);
        return seconds_ > 0 ? std::max<Loop::Duration>(std::chrono::duration_cast<Loop::Duration>(
                                                           std::chrono::duration<double>(seconds_)),
                                                       500ms)
                            : usual;
    }
    static double size(std::uint64_t value) { return static_cast<double>(value); }
    static std::optional<double> number(std::optional<int> value) {
        return value ? std::optional<double>(*value) : std::nullopt;
    }

    double seconds_ = interval_default;
    minnow::System system_;
};

} // namespace

std::unique_ptr<api::System> api::System::create(Loop &loop) {
    return std::make_unique<SystemModule>(loop);
}

} // namespace minnow
