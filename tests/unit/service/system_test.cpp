#include "service/system.hpp"

#include "../support/loop_fixture.hpp"
#include "base/errand.hpp"
#include "support/drives.hpp"

#include <cmath>
#include <format>

namespace minnow {
namespace {

using namespace std::chrono_literals;

class Watch : public Effect {
  public:
    explicit Watch(std::function<void()> read) : read_(std::move(read)) {}
    int runs = 0;

  private:
    void run() override {
        ++runs;
        read_();
    }
    std::function<void()> read_;
};

class SystemTest : public testing::LoopFixture {
  protected:
    SystemTest() {
        put("proc/meminfo", "MemTotal:       16000000 kB\nMemFree:          100000 kB\n"
                            "MemAvailable:   12000000 kB\nSwapCached:            0 kB\n"
                            "SwapTotal:       8000000 kB\nSwapFree:        2000000 kB\n");
        put("proc/loadavg", "1.50 0.75 0.10 2/1000 12345\n");
        ticks(0, 0);
        net(0, 0);
        system = std::make_unique<System>(*loop, folder);
    }

    // Two cores. The second one is always idle.
    void ticks(int busy, int idle) const {
        put("proc/stat", std::format("cpu  {} 0 0 {} 0 0 0 0 7 7\ncpu0 {} 0 0 {} 0 0 0 0 7 7\n"
                                     "cpu1 0 0 0 {} 0 0 0 0 0 0\nintr 1 2 3\n",
                                     busy, idle * 2 + busy, busy, idle, idle + busy));
    }
    void net(std::uint64_t down, std::uint64_t up) const {
        put("proc/net/dev", std::format("Inter-|   Receive\n face |bytes\n"
                                        "    lo: 5000 1 0 0 0 0 0 0 5000 1 0 0 0 0 0 0\n"
                                        "  eth0:{} 1 0 0 0 0 0 0 {} 1 0 0 0 0 0 0\n"
                                        " tun0: {} 1 0 0 0 0 0 0 {} 1 0 0 0 0 0 0\n",
                                        down, up, down, up));
    }
    void sensor(const std::string &folder_name, const std::string &chip, int value,
                const std::string &label = "") const {
        const auto place = "sys/class/hwmon/" + folder_name;
        put(place + "/name", chip + "\n");
        put(place + "/temp1_input", std::to_string(value) + "\n");
        if (!label.empty()) {
            put(place + "/temp1_label", label + "\n");
        }
    }
    // How many of the measured files are open.
    int open_files() const {
        int count = 0;
        std::error_code error;
        for (const auto &file : std::filesystem::directory_iterator("/proc/self/fd")) {
            count += std::filesystem::read_symlink(file, error).string().starts_with(folder);
        }
        return count;
    }
    int wakeups(Loop::Duration time) {
        const auto end = Loop::Clock::now() + time;
        int count = 0;
        while (Loop::Clock::now() < end) {
            loop->turn(end - Loop::Clock::now());
            ++count;
        }
        return count - 1;
    }

    Reactor reactor{*loop};
    std::unique_ptr<System> system;
    Scope readers;
};

TEST_F(SystemTest, ShowsMemoryAtOnce) {
    EXPECT_EQ(system->memory(), (Memory{16000000ULL * 1024, 4000000ULL * 1024}));
    EXPECT_EQ(system->memory_percent(), 25);
    EXPECT_EQ(system->swap(), (Memory{8000000ULL * 1024, 6000000ULL * 1024}));
    EXPECT_EQ(system->swap_percent(), 75);
    EXPECT_EQ(system->load(), (std::array{1.5, 0.75, 0.1}));
    EXPECT_GT(system->uptime(), 0s);
}

TEST_F(SystemTest, ComparesProcessorTime) {
    ticks(100, 1000);
    std::optional<int> cpu;
    std::vector<int> cores;
    auto &watch = readers.add<Watch>([&] {
        cpu = system->cpu(500ms);
        cores = system->cores(500ms);
    });
    EXPECT_FALSE(cpu);
    EXPECT_TRUE(cores.empty());
    // The first core was busy for 60 of 100 ticks.
    ticks(160, 1040);
    ASSERT_TRUE(until([&] { return cpu.has_value(); }));
    EXPECT_EQ(*cpu, 30);
    EXPECT_EQ(cores, (std::vector{60, 0}));
    ticks(260, 1040);
    ASSERT_TRUE(until([&] { return cpu == 50; }));
    EXPECT_EQ(cores, (std::vector{100, 0}));
    // Nothing moves, so there is no news after it became zero.
    ASSERT_TRUE(until([&] { return cpu == 0; }));
    const int runs = watch.runs;
    run_for(1200ms);
    EXPECT_EQ(watch.runs, runs);
}

TEST_F(SystemTest, FollowsTraffic) {
    put("sys/class/net/eth0/device/id", "1");
    std::optional<Traffic> traffic;
    std::vector<NetworkInterface> interfaces;
    auto start = Loop::Clock::now();
    readers.add<Watch>([&] {
        traffic = system->traffic(500ms);
        interfaces = system->interfaces(500ms);
    });
    EXPECT_FALSE(traffic);
    net(1000000, 2000000);
    ASSERT_TRUE(until([&] { return traffic.has_value(); }));
    const double seconds = std::chrono::duration<double>(Loop::Clock::now() - start).count();
    // The tunnel is not counted twice.
    EXPECT_GE(static_cast<double>(traffic->down), 1000000 / seconds * 0.99);
    EXPECT_LE(traffic->down, 1000000 / 0.25);
    EXPECT_NEAR(static_cast<double>(traffic->up), 2.0 * static_cast<double>(traffic->down), 2);
    ASSERT_EQ(interfaces.size(), 3U);
    EXPECT_EQ(interfaces[1], (NetworkInterface{"eth0", *traffic}));
    EXPECT_EQ(interfaces[2], (NetworkInterface{"tun0", *traffic}));
    EXPECT_EQ(interfaces[0].traffic, Traffic{});
    // The device starts over.
    net(5, 5);
    ASSERT_TRUE(until([&] { return traffic == Traffic{}; }));
}

TEST_F(SystemTest, GivesEachReaderItsPace) {
    // Something new every time.
    int step = 0;
    int fast = 0, slow = 0;
    const auto begin = Loop::Clock::now();
    readers.add<Watch>([&] {
        system->load(500ms);
        ++fast;
        put("proc/loadavg", std::format("{}.00 0.00 0.00 1/1 1\n", ++step));
    });
    readers.add<Watch>([&] {
        system->load(1900ms); // the same as every second
        ++slow;
    });
    ASSERT_TRUE(until([&] { return slow == 4; }));
    const auto time = Loop::Clock::now() - begin;
    EXPECT_GE(time, 3s);
    EXPECT_GT(fast, slow);
    EXPECT_LE(fast, time / 500ms + 1);
}

TEST_F(SystemTest, SharesWakeups) {
    readers.add<Watch>([&] { system->load(1s); });
    run_for(130ms);
    readers.add<Watch>([&] { system->memory(1s); });
    run_for(130ms);
    std::optional<int> cpu;
    readers.add<Watch>([&] { cpu = system->cpu(2s); });
    ASSERT_TRUE(until([&] { return cpu.has_value(); }));
    // One for each second.
    const int count = wakeups(3s);
    EXPECT_GE(count, 1);
    EXPECT_LE(count, 3);
}

TEST_F(SystemTest, SleepsWhenNobodyReads) {
    auto &watch = readers.add<Watch>([&] {
        system->cpu(500ms);
        system->traffic(500ms);
        system->memory(500ms);
        system->gpu(500ms);
        system->temperature(500ms);
    });
    EXPECT_EQ(open_files(), 3);
    readers.remove(watch);
    // The next measurement notices that nobody is there. What remains is to
    // stop the service a few seconds later.
    ASSERT_TRUE(until([&] { return open_files() == 0; }));
    EXPECT_EQ(wakeups(1s), 0);
    Reactor::stop_unused_services();
    EXPECT_EQ(wakeups(1s), 0);
    // It starts again from nothing.
    EXPECT_FALSE(system->cpu());
}

TEST_F(SystemTest, AveragesBetweenRareLooks) {
    EXPECT_FALSE(system->cpu());
    run_for(400ms);
    ticks(100, 0);
    EXPECT_EQ(system->cpu(), 50);
}

TEST_F(SystemTest, FindsTheProcessorSensor) {
    EXPECT_FALSE(system->temperature());
    Reactor::stop_unused_services();
    sensor("hwmon0", "acpitz", 27800);
    sensor("hwmon1", "nvme", 40000, "Composite");
    sensor("hwmon10", "k10temp", 61500, "Tctl");
    std::optional<int> value;
    readers.add<Watch>([&] { value = system->temperature(500ms); });
    ASSERT_TRUE(until([&] { return value.has_value(); }));
    EXPECT_EQ(value, 62);
    // It moves to another place, as after some kinds of sleep.
    put("sys/class/hwmon/hwmon10/temp1_input", "");
    std::filesystem::remove_all(path("sys/class/hwmon/hwmon10"));
    put("sys/class/hwmon/hwmon11/name", "k10temp\n");
    put("sys/class/hwmon/hwmon11/temp1_input", "50000\n");
    ASSERT_TRUE(until([&] { return value == 50; }));
}

TEST_F(SystemTest, FindsTheSensorsOfOlderProcessors) {
    const auto temperature = [&] {
        Reactor::stop_unused_services();
        return system->temperature();
    };
    sensor("hwmon0", "acpitz", 27800);
    put("sys/class/hwmon/hwmon1/name", "coretemp\n");
    EXPECT_EQ(temperature(), 28) << "a chip without sensors does not count";
    put("sys/class/hwmon/hwmon1/temp2_input", "45000\n");
    put("sys/class/hwmon/hwmon1/temp3_input", "47000\n");
    EXPECT_EQ(temperature(), 45);
}

TEST_F(SystemTest, ListsSensors) {
    sensor("hwmon0", "acpitz", 27800);
    sensor("hwmon1", "nvme", 40125, "Composite");
    sensor("hwmon2", "drivetemp", 30000);
    sensor("hwmon3", "amdgpu", -5000, "edge");
    put("sys/class/hwmon/hwmon4/name", "mute\n");
    put("sys/class/hwmon/hwmon4/temp1_input", "");
    EXPECT_EQ(system->sensors(),
              (std::vector<Sensor>{
                  {"acpitz", "", 27.8}, {"nvme", "Composite", 40.125}, {"amdgpu", "edge", -5}}));
}

TEST_F(SystemTest, LeavesSleepingSensorsAlone) {
    sensor("hwmon0", "acpitz", 27800);
    sensor("hwmon1", "amdgpu", 40000, "edge");
    put("sys/class/hwmon/hwmon1/temp2_input", "41000\n");
    put("sys/class/hwmon/hwmon1/device/power/runtime_status", "suspended\n");
    sensor("hwmon2", "nvme", 35000);
    put("sys/class/hwmon/hwmon2/device/power/runtime_status", "unsupported\n");
    std::vector<Sensor> sensors;
    readers.add<Watch>([&] { sensors = system->sensors(500ms); });
    EXPECT_EQ(sensors, (std::vector<Sensor>{{"acpitz", "", 27.8}, {"nvme", "", 35}}));
    put("sys/class/hwmon/hwmon1/device/power/runtime_status", "active\n");
    ASSERT_TRUE(until([&] { return sensors.size() == 4; }));
    EXPECT_EQ(sensors[2], (Sensor{"amdgpu", "", 41}));
}

TEST_F(SystemTest, LeavesSleepingCardsAlone) {
    EXPECT_FALSE(system->gpu());
    Reactor::stop_unused_services();
    put("sys/class/drm/card0/device/gpu_busy_percent", "90\n");
    put("sys/class/drm/card0/device/power/runtime_status", "suspended\n");
    put("sys/class/drm/card1/device/gpu_busy_percent", "42\n");
    put("sys/class/drm/card1/device/power/runtime_status", "active\n");
    put("sys/class/drm/card1-DP-1/device/gpu_busy_percent", "100\n");
    EXPECT_EQ(system->gpu(), 42);
}

TEST_F(SystemTest, AsksACardAgainAfterItFailed) {
    put("sys/class/drm/card0/device/gpu_busy_percent", "90\n");
    std::optional<int> value;
    readers.add<Watch>([&] { value = system->gpu(500ms); });
    EXPECT_EQ(value, 90);
    put("sys/class/drm/card0/device/gpu_busy_percent", "");
    ASSERT_TRUE(until([&] { return value != 90; }));
    EXPECT_FALSE(value);
    put("sys/class/drm/card0/device/gpu_busy_percent", "50\n");
    ASSERT_TRUE(until([&] { return value.has_value(); }));
    EXPECT_EQ(value, 50);
}

TEST_F(SystemTest, ListsDisks) {
    std::filesystem::create_directories(path("boot"));
    std::filesystem::create_directories(path("my disk"));
    put("proc/self/mountinfo",
        "22 1 0:20 / /proc rw,relatime shared:5 - proc proc rw\n"
        "34 2 253:0 / / rw,relatime shared:1 - ext4 /dev/mapper/root rw\n"
        "35 2 253:0 /home /home rw,relatime shared:1 master:3 - ext4 /dev/mapper/root rw\n"
        "36 34 259:1 / /boot rw,relatime shared:113 - vfat /dev/nvme0n1p1 rw,utf8\n"
        "37 34 0:44 / /my\\040disk rw,relatime - btrfs /dev/sda1 rw\n"
        "38 34 0:45 /sub /my\\040disk/sub rw,relatime - btrfs /dev/sda1 rw\n"
        "39 34 0:46 / /tmp rw - tmpfs tmpfs rw\n"
        "40 34 7:0 / /snap rw - squashfs /dev/loop0 rw\n"
        "41 34 0:50 / /net rw - nfs4 server:/files rw\n"
        "42 34 0:51 / /gone rw - ext4 /dev/sdz1 rw\n"
        "nonsense\n");
    const auto &disks = system->disks();
    ASSERT_EQ(disks.size(), 3U);
    EXPECT_EQ(disks[0].folder, "/");
    EXPECT_EQ(disks[0].device, "/dev/mapper/root");
    EXPECT_EQ(disks[1].folder, "/boot");
    EXPECT_EQ(disks[1].file_system, "vfat");
    EXPECT_EQ(disks[2].folder, "/my disk");
    EXPECT_GT(disks[0].total, 0U);
    EXPECT_GE(disks[0].total, disks[0].used);
    EXPECT_GE(disks[0].percent, 0);
    EXPECT_LE(disks[0].percent, 100);
}

TEST_F(SystemTest, KeepsTheLastValuesOfADiskThatDoesNotAnswer) {
    testing::with_drives(folder, [&](testing::Drives &drives) {
        std::filesystem::create_directory_symlink(folder, path("disk"));
        put("proc/self/mountinfo", "35 2 253:1 / /dead rw - fuseblk /dev/sdb1 rw\n"
                                   "36 2 253:2 / /disk rw - fuseblk /dev/sdc1 rw\n"
                                   "37 2 253:3 / /live rw - ext4 /dev/sdd1 rw\n");
        drive_patience = 200ms;
        std::vector<Disk> disks;
        readers.add<Watch>([&] { disks = system->disks(100ms); });
        ASSERT_EQ(disks.size(), 2U) << "nothing is known about the dead one";
        EXPECT_EQ(disks[0].folder, "/disk");
        EXPECT_EQ(disks[1].folder, "/live");
        const auto total = disks[0].total;
        EXPECT_GT(total, 0U);

        std::filesystem::remove(path("disk"));
        std::filesystem::create_directory_symlink(drives.dead, path("disk"));
        // Shows that it has measured again.
        put("proc/self/mountinfo", "36 2 253:2 / /disk rw - fuseblk /dev/sdc1 rw\n");
        ASSERT_TRUE(until([&] { return disks.size() == 1; }));
        EXPECT_EQ(disks[0].folder, "/disk");
        EXPECT_EQ(disks[0].total, total);
    });
}

TEST_F(SystemTest, SurvivesNonsense) {
    const auto read_all = [&] {
        system->cpu(500ms);
        system->cores(500ms);
        system->memory_percent(500ms);
        system->swap_percent(500ms);
        system->load(500ms);
        system->traffic(500ms);
        system->interfaces(500ms);
        system->disks(500ms);
        system->temperature(500ms);
        system->sensors(500ms);
        system->gpu(500ms);
    };
    const std::vector<std::string> texts = {
        "",
        "\n\n\n",
        "cpu",
        "cpu \ncpu0 -1 99999999999999999999999 x\n",
        "MemTotal: 5\nMemAvailable: 99999999999999999\nSwapTotal:\nSwapFree: 1",
        std::string(100000, 'x'),
        std::string("\0\xff:\0 - \\", 9),
        "nan inf 1e999 1/1 1",
        "inf"};
    for (const auto &text : texts) {
        for (const auto *file :
             {"proc/stat", "proc/meminfo", "proc/loadavg", "proc/net/dev", "proc/self/mountinfo",
              "sys/class/hwmon/hwmon0/name", "sys/class/hwmon/hwmon0/temp1_input",
              "sys/class/drm/card0/device/gpu_busy_percent"}) {
            put(file, text);
        }
        read_all();
        run_for(150ms);
        read_all();
        run_for(150ms);
        for (const double value : system->load()) {
            EXPECT_TRUE(std::isfinite(value));
        }
        for (const auto &sensor : system->sensors()) {
            EXPECT_TRUE(std::isfinite(sensor.celsius));
        }
        EXPECT_GE(system->memory_percent(), 0);
        EXPECT_LE(system->memory_percent(), 100);
        EXPECT_LE(system->cpu().value_or(0), 100);
        Reactor::stop_unused_services();
    }
}

// This computer, which may not have everything.
TEST_F(SystemTest, ReadsTheRealFiles) {
    System real(*loop);
    std::optional<int> cpu;
    std::optional<Traffic> traffic;
    readers.add<Watch>([&] {
        cpu = real.cpu(500ms);
        traffic = real.traffic(500ms);
    });
    ASSERT_TRUE(until([&] { return cpu && traffic; }));
    EXPECT_GE(*cpu, 0);
    EXPECT_GT(real.memory().total, 0U);
    EXPECT_GT(real.memory().used, 0U);
    EXPECT_GT(real.load()[0], 0);
    EXPECT_FALSE(real.disks().empty());
}

} // namespace
} // namespace minnow
