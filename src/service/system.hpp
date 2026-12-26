#pragma once

#include "base/fd.hpp"
#include "base/loop.hpp"
#include "base/reactive.hpp"

#include <array>
#include <chrono>
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace minnow {

// In bytes. Used is what programs could not get, so caches count as free.
struct Memory {
    std::uint64_t total = 0;
    std::uint64_t used = 0;
    bool operator==(const Memory &) const = default;
};

// Bytes per second.
struct Traffic {
    std::uint64_t down = 0;
    std::uint64_t up = 0;
    bool operator==(const Traffic &) const = default;
};

struct NetworkInterface {
    std::string name;
    Traffic traffic;
    bool operator==(const NetworkInterface &) const = default;
};

struct Disk {
    // The folder where its files are.
    std::string folder;
    std::string device;
    std::string file_system;
    std::uint64_t total = 0;
    std::uint64_t used = 0;
    std::uint64_t available = 0;
    // As df shows it.
    int percent = 0;
    bool operator==(const Disk &) const = default;
};

struct Sensor {
    // The kernel's names, such as "k10temp" and "Tctl". A label may be empty.
    std::string chip;
    std::string label;
    double celsius = 0;
    bool operator==(const Sensor &) const = default;
};

// How busy the computer is. Nothing tells when these values change, so they
// are measured while someone reads them. Each reader says how often it wants a
// new value. Readers of the same thing share one measurement, which is made as
// often as the most eager one needs, and the others hear of it at their own
// pace. Everything is measured at the same moments, to wake up less.
class System final : public Service {
  public:
    using Duration = Loop::Duration;

    // The folder has "proc" and "sys" in it, and is for tests.
    explicit System(Loop &loop, std::string root = {});

    // Percent of all cores together, and of each. The first value comes after a
    // quarter of a second.
    std::optional<int> cpu(Duration every = std::chrono::seconds(2));
    const std::vector<int> &cores(Duration every = std::chrono::seconds(2));

    int memory_percent(Duration every = std::chrono::seconds(5));
    const Memory &memory(Duration every = std::chrono::seconds(5));
    // Zero without swap.
    int swap_percent(Duration every = std::chrono::seconds(5));
    const Memory &swap(Duration every = std::chrono::seconds(5));

    // Programs that want to run, averaged over 1, 5 and 15 minutes.
    const std::array<double, 3> &load(Duration every = std::chrono::seconds(5));
    std::chrono::seconds uptime(Duration every = std::chrono::minutes(1));

    // What goes through real network devices. Traffic inside this computer, such
    // as that of containers, does not count, and a VPN does not count twice.
    std::optional<Traffic> traffic(Duration every = std::chrono::seconds(2));
    // All of them, also virtual ones.
    const std::vector<NetworkInterface> &interfaces(Duration every = std::chrono::seconds(2));

    // Disks of this computer. Those on the network could make Minnow wait.
    const std::vector<Disk> &disks(Duration every = std::chrono::minutes(1));

    // Of the processor, in degrees Celsius. Empty if there is no known sensor.
    std::optional<int> temperature(Duration every = std::chrono::seconds(5));
    // All sensors but those of hard disks, which would keep them awake. Asking an
    // SSD takes 2 ms.
    const std::vector<Sensor> &sensors(Duration every = std::chrono::seconds(10));

    // Percent of the busiest graphics card. Only AMD tells this in a file. A card
    // that is switched off stays off.
    std::optional<int> gpu(Duration every = std::chrono::seconds(2));

  private:
    enum class Metric : std::uint8_t {
        cpu,
        cores,
        memory,
        memory_percent,
        swap,
        swap_percent,
        load,
        uptime,
        traffic,
        interfaces,
        disks,
        temperature,
        sensors,
        gpu
    };
    static constexpr std::size_t metrics = 14;
    // What is measured together, because it is in the same place.
    enum class Group : std::uint8_t {
        processor,
        memory,
        load,
        uptime,
        network,
        disks,
        temperature,
        sensors,
        gpu
    };
    static constexpr std::size_t groups = 9;
    static constexpr std::array<std::chrono::milliseconds, 10> rates{
        std::chrono::milliseconds(500), std::chrono::seconds(1),  std::chrono::seconds(2),
        std::chrono::seconds(3),        std::chrono::seconds(5),  std::chrono::seconds(10),
        std::chrono::seconds(20),       std::chrono::seconds(30), std::chrono::minutes(1),
        std::chrono::minutes(5)};

    // Time that a processor has spent since the start.
    struct Ticks {
        std::uint64_t busy = 0;
        std::uint64_t total = 0;
    };
    struct Counter {
        std::string name;
        bool physical = false;
        bool seen = false;
        std::uint64_t down = 0;
        std::uint64_t up = 0;
    };
    struct Card {
        std::string folder;
        Fd busy;
        Fd power;
    };
    struct Plan {
        // The next measurement is an early one, to compare with the first.
        bool early = false;
        Loop::Clock::time_point last{};
        Loop::Clock::time_point next{};
    };
    // Everything that is dropped when nobody reads.
    struct State {
        std::array<std::uint16_t, metrics> asked{}; // a bit for each rate
        std::array<std::uint16_t, metrics> news{};  // rates whose readers have not heard
        std::array<Plan, groups> plans{};

        Fd stat, meminfo, loadavg, net, thermometer;
        Loop::Clock::time_point stat_time{};
        Loop::Clock::time_point net_time{};
        std::optional<Ticks> cpu_ticks;
        std::vector<Ticks> core_ticks;
        std::vector<Counter> counters;
        std::vector<Card> cards;
        std::vector<std::pair<std::string, Sensor>> sensor_files;

        std::optional<int> cpu, temperature, gpu;
        std::vector<int> cores;
        Memory memory, swap;
        int memory_percent = 0, swap_percent = 0;
        std::array<double, 3> load{};
        std::chrono::seconds uptime{};
        std::optional<Traffic> traffic;
        std::vector<NetworkInterface> interfaces;
        std::vector<Disk> disks;
        std::vector<Sensor> sensors;
    };

    static Group group_of(Metric metric) noexcept;
    static Field field_of(std::size_t metric, std::size_t rate) noexcept;

    void start() override;
    void stop() noexcept override;
    void want(Metric metric, Duration every);
    void tick();
    void plan(std::size_t group);
    void schedule();
    void forget(Metric metric);
    void close(Group group);
    template <typename Value> void set(Metric metric, Value &value, Value next);
    bool asked(Metric metric) const noexcept;

    void measure(Group group, bool first);
    void measure_processor();
    void measure_memory();
    void measure_load();
    void measure_network();
    void measure_disks();
    void find_thermometer();
    void measure_temperature(bool first);
    void find_sensors();
    void measure_sensors();
    void find_cards();
    void measure_gpu();

    std::string root_;
    Loop::Timer timer_;
    Loop::Clock::time_point begin_{};
    State now_;
};

} // namespace minnow
