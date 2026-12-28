#include "service/system.hpp"

#include "base/errand.hpp"
#include "base/files.hpp"

#include <algorithm>
#include <bit>
#include <cerrno>
#include <charconv>
#include <cmath>
#include <cstring>
#include <ctime>
#include <dirent.h>
#include <fcntl.h>
#include <memory>
#include <sys/statvfs.h>
#include <unistd.h>
#include <utility>

namespace minnow {
namespace {

using namespace std::chrono_literals;

constexpr auto early = 250ms;
// Less time than this between two measurements says little about a rate.
constexpr auto shortest = 100ms;
constexpr const char *busy_file = "gpu_busy_percent";

// Reads a file of the kernel, which stays open: that saves most of the work.
std::string read_again(Fd &file, const std::string &path, std::size_t limit) {
    if (!file) {
        file.reset(open(path.c_str(), O_RDONLY | O_CLOEXEC));
    }
    std::string text;
    text.resize_and_overwrite(limit, [&](char *data, std::size_t size) {
        std::size_t done = 0;
        while (done < size) {
            const auto count =
                pread(file.get(), data + done, size - done, static_cast<off_t>(done));
            if (count < 0 && errno == EINTR) {
                continue;
            }
            if (count <= 0) {
                break;
            }
            done += static_cast<std::size_t>(count);
        }
        return done;
    });
    if (text.empty()) {
        file.reset();
    }
    return text;
}

// Takes the text up to a character, and the character.
std::string_view take(std::string_view &text, char end) {
    const auto at = std::min(text.find(end), text.size());
    const auto result = text.substr(0, at);
    text.remove_prefix(std::min(at + 1, text.size()));
    return result;
}

std::string_view take_word(std::string_view &text) {
    text.remove_prefix(std::min(text.find_first_not_of(" \t"), text.size()));
    return take(text, ' ');
}

template <typename Number> Number number(std::string_view text) {
    Number result{};
    std::from_chars(text.data(), text.data() + text.size(), result);
    if constexpr (std::is_floating_point_v<Number>) {
        return std::isfinite(result) ? result : 0;
    }
    return result;
}

int percent(std::uint64_t part, std::uint64_t whole) {
    return whole == 0 ? 0
                      : static_cast<int>(std::lround(100.0 * static_cast<double>(part) /
                                                     static_cast<double>(whole)));
}

std::string read_word(const std::string &path) {
    auto text = read_file(path, 256).value_or("");
    text.resize(std::min(text.find('\n'), text.size()));
    return text;
}

// Whether a device sleeps to save power. Asking does not wake it, but most
// other questions do.
bool sleeps(std::string_view status) {
    return status.starts_with("suspend");
}

// The names in a folder of /sys, in order.
std::vector<std::string> names_in(const std::string &folder) {
    std::vector<std::string> names;
    const std::unique_ptr<DIR, decltype([](DIR *dir) { closedir(dir); })> entries(
        opendir(folder.c_str()));
    while (const auto *entry = entries ? readdir(entries.get()) : nullptr) {
        if (entry->d_name[0] != '.' && names.size() < 1024) {
            names.emplace_back(entry->d_name);
        }
    }
    std::ranges::sort(names);
    return names;
}

// The kernel writes spaces and the like in names of folders as \040.
std::string unescape(std::string_view text) {
    std::string result;
    for (std::size_t i = 0; i < text.size(); ++i) {
        int code = 0;
        if (text[i] == '\\' && i + 3 < text.size() &&
            std::from_chars(text.data() + i + 1, text.data() + i + 4, code, 8).ptr ==
                text.data() + i + 4) {
            result += static_cast<char>(code);
            i += 3;
        } else {
            result += text[i];
        }
    }
    return result;
}

} // namespace

System::System(Loop &loop, std::string root)
    : root_(std::move(root)), timer_(loop, [this] { tick(); }) {}

System::Group System::group_of(Metric metric) noexcept {
    switch (metric) {
    case Metric::cpu:
    case Metric::cores:
        return Group::processor;
    case Metric::memory:
    case Metric::memory_percent:
    case Metric::swap:
    case Metric::swap_percent:
        return Group::memory;
    case Metric::load:
        return Group::load;
    case Metric::uptime:
        return Group::uptime;
    case Metric::traffic:
    case Metric::interfaces:
        return Group::network;
    case Metric::disks:
        return Group::disks;
    case Metric::temperature:
        return Group::temperature;
    case Metric::sensors:
        return Group::sensors;
    case Metric::gpu:
        return Group::gpu;
    }
    return Group::processor;
}

Source::Field System::field_of(std::size_t metric, std::size_t rate) noexcept {
    return static_cast<Field>(metric * rates.size() + rate);
}

std::optional<int> System::cpu(Duration every) {
    want(Metric::cpu, every);
    return now_.cpu;
}

const std::vector<int> &System::cores(Duration every) {
    want(Metric::cores, every);
    return now_.cores;
}

int System::memory_percent(Duration every) {
    want(Metric::memory_percent, every);
    return now_.memory_percent;
}

const Memory &System::memory(Duration every) {
    want(Metric::memory, every);
    return now_.memory;
}

int System::swap_percent(Duration every) {
    want(Metric::swap_percent, every);
    return now_.swap_percent;
}

const Memory &System::swap(Duration every) {
    want(Metric::swap, every);
    return now_.swap;
}

const std::array<double, 3> &System::load(Duration every) {
    want(Metric::load, every);
    return now_.load;
}

std::chrono::seconds System::uptime(Duration every) {
    want(Metric::uptime, every);
    return now_.uptime;
}

std::optional<Traffic> System::traffic(Duration every) {
    want(Metric::traffic, every);
    return now_.traffic;
}

const std::vector<NetworkInterface> &System::interfaces(Duration every) {
    want(Metric::interfaces, every);
    return now_.interfaces;
}

const std::vector<Disk> &System::disks(Duration every) {
    want(Metric::disks, every);
    return now_.disks;
}

std::optional<int> System::temperature(Duration every) {
    want(Metric::temperature, every);
    return now_.temperature;
}

const std::vector<Sensor> &System::sensors(Duration every) {
    want(Metric::sensors, every);
    return now_.sensors;
}

std::optional<int> System::gpu(Duration every) {
    want(Metric::gpu, every);
    return now_.gpu;
}

void System::start() {
    begin_ = Loop::Clock::now();
}

void System::stop() noexcept {
    timer_.stop();
    now_ = {};
}

bool System::asked(Metric metric) const noexcept {
    return now_.asked[static_cast<std::size_t>(metric)] != 0;
}

template <typename Value> void System::set(Metric metric, Value &value, Value next) {
    if (value != next) {
        value = std::move(next);
        now_.news[static_cast<std::size_t>(metric)] = 0xffff;
    }
}

void System::want(Metric metric, Duration every) {
    // The slowest rate that is often enough.
    const auto after = std::ranges::upper_bound(rates, std::max<Duration>(every, rates[0]));
    const auto rate = static_cast<std::size_t>(after - rates.begin()) - 1;
    const auto index = static_cast<std::size_t>(metric);
    read(field_of(index, rate));
    auto &bits = now_.asked[index];
    const auto bit = static_cast<std::uint16_t>(1U << rate);
    if ((bits & bit) != 0) {
        return;
    }
    const bool first = bits == 0;
    bits = static_cast<std::uint16_t>(bits | bit);
    const auto group = group_of(metric);
    auto &plan = now_.plans[static_cast<std::size_t>(group)];
    if (first) {
        measure(group, true);
        plan.early = plan.early || group == Group::processor || group == Group::network;
    }
    if (plan.next == Loop::Clock::time_point{}) {
        plan.last = Loop::Clock::now();
    }
    // This reader gets the newest value now.
    now_.news[index] = static_cast<std::uint16_t>(now_.news[index] & ~bit);
    this->plan(static_cast<std::size_t>(group));
    schedule();
}

// All measurements fall on multiples of their rate, counted from the start.
void System::plan(std::size_t group) {
    auto &plan = now_.plans[group];
    const auto now = Loop::Clock::now();
    if (plan.early) {
        plan.next = now + early;
        return;
    }
    std::size_t fastest = rates.size();
    for (std::size_t i = 0; i < metrics; ++i) {
        if (static_cast<std::size_t>(group_of(static_cast<Metric>(i))) == group &&
            now_.asked[i] != 0) {
            fastest = std::min(fastest, static_cast<std::size_t>(std::countr_zero(now_.asked[i])));
        }
    }
    if (fastest == rates.size()) {
        plan.next = {};
        return;
    }
    const Duration rate = rates[fastest];
    plan.next = begin_ + ((now - begin_) / rate + 1) * rate;
}

void System::schedule() {
    auto next = Loop::Clock::time_point::max();
    for (const auto &plan : now_.plans) {
        if (plan.next != Loop::Clock::time_point{}) {
            next = std::min(next, plan.next);
        }
    }
    if (next == Loop::Clock::time_point::max()) {
        timer_.stop();
        return;
    }
    // Being a little late lets it share a wakeup with something else.
    const auto delay = std::max<Duration>(next - Loop::Clock::now(), {});
    timer_.start(delay, delay / 16);
}

void System::tick() {
    const auto now = Loop::Clock::now();
    for (std::size_t index = 0; index < metrics; ++index) {
        auto &bits = now_.asked[index];
        for (std::size_t rate = 0; rate < rates.size(); ++rate) {
            if ((bits >> rate & 1U) != 0 && !used(field_of(index, rate))) {
                bits = static_cast<std::uint16_t>(bits & ~(1U << rate));
                if (bits == 0) {
                    forget(static_cast<Metric>(index));
                }
            }
        }
    }
    for (std::size_t group = 0; group < groups; ++group) {
        auto &plan = now_.plans[group];
        if (plan.next == Loop::Clock::time_point{}) {
            continue;
        }
        const auto of_group = [&](std::size_t metric) {
            return static_cast<std::size_t>(group_of(static_cast<Metric>(metric))) == group;
        };
        bool any = false;
        for (std::size_t metric = 0; metric < metrics; ++metric) {
            any = any || (of_group(metric) && now_.asked[metric] != 0);
        }
        if (!any) {
            close(static_cast<Group>(group));
            plan = {};
            continue;
        }
        if (plan.next <= now) {
            measure(static_cast<Group>(group), false);
            for (std::size_t metric = 0; metric < metrics; ++metric) {
                if (!of_group(metric)) {
                    continue;
                }
                for (std::size_t rate = 0; rate < rates.size(); ++rate) {
                    const auto bit = 1U << rate;
                    const Duration every = rates[rate];
                    const bool due =
                        plan.early || (now - begin_) / every != (plan.last - begin_) / every;
                    if (due && (now_.asked[metric] & now_.news[metric] & bit) != 0) {
                        now_.news[metric] = static_cast<std::uint16_t>(now_.news[metric] & ~bit);
                        changed(field_of(metric, rate));
                    }
                }
            }
            plan.early = false;
            plan.last = now;
            this->plan(group);
        }
    }
    schedule();
}

// Old values would be wrong when someone reads them again. The counters stay a
// few seconds longer, until the service stops. That way, a config that looks at
// the load now and then gets the average since the last time.
void System::forget(Metric metric) {
    switch (metric) {
    case Metric::cpu:
        now_.cpu.reset();
        break;
    case Metric::cores:
        now_.cores = {};
        break;
    case Metric::traffic:
        now_.traffic.reset();
        break;
    case Metric::interfaces:
        now_.interfaces = {};
        break;
    case Metric::disks:
        now_.disks = {};
        break;
    case Metric::sensors:
        now_.sensors = {};
        break;
    default:
        break;
    }
}

void System::close(Group group) {
    switch (group) {
    case Group::processor:
        now_.stat.reset();
        break;
    case Group::memory:
        now_.meminfo.reset();
        break;
    case Group::load:
        now_.loadavg.reset();
        break;
    case Group::network:
        now_.net.reset();
        break;
    case Group::temperature:
        now_.thermometer.reset();
        break;
    case Group::sensors:
        now_.sensor_files = {};
        break;
    case Group::gpu:
        now_.cards.clear();
        break;
    case Group::uptime:
    case Group::disks:
        break;
    }
}

void System::measure(Group group, bool first) {
    switch (group) {
    case Group::processor:
        measure_processor();
        break;
    case Group::memory:
        measure_memory();
        break;
    case Group::load:
        measure_load();
        break;
    case Group::uptime: {
        timespec time{};
        clock_gettime(CLOCK_BOOTTIME, &time);
        set(Metric::uptime, now_.uptime, std::chrono::seconds(time.tv_sec));
        break;
    }
    case Group::network:
        measure_network();
        break;
    case Group::disks:
        measure_disks();
        break;
    case Group::temperature:
        measure_temperature(first);
        break;
    case Group::sensors:
        if (first) {
            find_sensors();
        }
        measure_sensors();
        break;
    case Group::gpu:
        if (first) {
            find_cards();
        }
        measure_gpu();
        break;
    }
}

void System::measure_processor() {
    const bool cores = asked(Metric::cores);
    const auto text = read_again(now_.stat, root_ + "/proc/stat", cores ? 262144 : 256);
    const auto time = Loop::Clock::now();
    const bool long_enough = time - now_.stat_time >= shortest;
    // The change since the last time, or nothing if this is the first.
    const auto load = [](const Ticks &before, const Ticks &after) {
        return after.total > before.total && after.busy >= before.busy
                   ? std::clamp(percent(after.busy - before.busy, after.total - before.total), 0,
                                100)
                   : 0;
    };
    std::vector<Ticks> all;
    std::string_view rest = text;
    while (rest.starts_with("cpu")) {
        auto line = take(rest, '\n');
        const bool total = take_word(line) == "cpu";
        Ticks ticks;
        // user nice system idle iowait irq softirq steal. Guests are part of user.
        for (int i = 0; i < 8; ++i) {
            const auto value = number<std::uint64_t>(take_word(line));
            ticks.total += value;
            ticks.busy += i == 3 || i == 4 ? 0 : value;
        }
        if (!total) {
            all.push_back(ticks);
            continue;
        }
        if (asked(Metric::cpu)) {
            if (now_.cpu_ticks && long_enough) {
                set(Metric::cpu, now_.cpu, std::optional(load(*now_.cpu_ticks, ticks)));
            }
            if (!now_.cpu_ticks || long_enough) {
                now_.cpu_ticks = ticks;
            }
        }
        if (!cores) {
            break;
        }
    }
    if (cores) {
        // A core was switched on or off.
        const bool same = all.size() == now_.core_ticks.size();
        if (same && long_enough) {
            std::vector<int> loads;
            loads.reserve(all.size());
            for (std::size_t i = 0; i < all.size(); ++i) {
                loads.push_back(load(now_.core_ticks[i], all[i]));
            }
            set(Metric::cores, now_.cores, std::move(loads));
        }
        if (!same || long_enough) {
            now_.core_ticks = std::move(all);
        }
    }
    if (long_enough) {
        now_.stat_time = time;
    }
}

void System::measure_memory() {
    const auto text = read_again(now_.meminfo, root_ + "/proc/meminfo", 4096);
    std::uint64_t total = 0, available = 0, swap_total = 0, swap_free = 0;
    std::string_view rest = text;
    while (!rest.empty()) {
        auto line = take(rest, '\n');
        const auto name = take(line, ':');
        auto *value = name == "MemTotal"       ? &total
                      : name == "MemAvailable" ? &available
                      : name == "SwapTotal"    ? &swap_total
                      : name == "SwapFree"     ? &swap_free
                                               : nullptr;
        if (value) {
            *value = number<std::uint64_t>(take_word(line)) * 1024;
        }
        if (name == "SwapFree") {
            break;
        }
    }
    const Memory memory{total, total - std::min(available, total)};
    const Memory swap{swap_total, swap_total - std::min(swap_free, swap_total)};
    set(Metric::memory, now_.memory, memory);
    set(Metric::memory_percent, now_.memory_percent, percent(memory.used, memory.total));
    set(Metric::swap, now_.swap, swap);
    set(Metric::swap_percent, now_.swap_percent, percent(swap.used, swap.total));
}

void System::measure_load() {
    const auto text = read_again(now_.loadavg, root_ + "/proc/loadavg", 128);
    std::string_view rest = text;
    std::array<double, 3> load{};
    for (auto &value : load) {
        value = number<double>(take_word(rest));
    }
    set(Metric::load, now_.load, load);
}

void System::measure_network() {
    const auto text = read_again(now_.net, root_ + "/proc/net/dev", 262144);
    const auto time = Loop::Clock::now();
    const auto elapsed = std::chrono::duration<double>(time - now_.net_time).count();
    if (!now_.counters.empty() && time - now_.net_time < shortest) {
        return;
    }
    const auto per_second = [&](std::uint64_t before, std::uint64_t after) {
        // A counter starts again when its device does.
        return after < before
                   ? 0
                   : static_cast<std::uint64_t>(static_cast<double>(after - before) / elapsed);
    };
    const bool first = now_.counters.empty();
    std::vector<NetworkInterface> interfaces;
    Traffic real, all;
    bool any_real = false;
    std::string_view rest = text;
    take(rest, '\n');
    take(rest, '\n');
    while (!rest.empty() && interfaces.size() < 1024) {
        auto line = take(rest, '\n');
        line.remove_prefix(std::min(line.find_first_not_of(' '), line.size()));
        const auto name = take(line, ':');
        if (name.empty() || name.contains('/')) {
            continue;
        }
        const auto down = number<std::uint64_t>(take_word(line));
        for (int i = 0; i < 7; ++i) {
            take_word(line);
        }
        const auto up = number<std::uint64_t>(take_word(line));
        auto known = std::ranges::find(now_.counters, name, &Counter::name);
        if (known == now_.counters.end()) {
            const auto device = root_ + "/sys/class/net/" + std::string(name) + "/device";
            now_.counters.push_back(
                {std::string(name), access(device.c_str(), F_OK) == 0, true, down, up});
            known = now_.counters.end() - 1;
        }
        const Traffic traffic{per_second(known->down, down), per_second(known->up, up)};
        known->seen = true;
        known->down = down;
        known->up = up;
        interfaces.push_back({known->name, traffic});
        if (known->physical) {
            any_real = true;
            real.down += traffic.down;
            real.up += traffic.up;
        }
        if (name != "lo") {
            all.down += traffic.down;
            all.up += traffic.up;
        }
    }
    std::erase_if(now_.counters,
                  [](Counter &counter) { return !std::exchange(counter.seen, false); });
    now_.net_time = time;
    if (first) {
        return;
    }
    // Inside a container, none of the devices looks real.
    set(Metric::traffic, now_.traffic, std::optional(any_real ? real : all));
    if (asked(Metric::interfaces)) {
        set(Metric::interfaces, now_.interfaces, std::move(interfaces));
    }
}

void System::measure_disks() {
    const auto text = read_file(root_ + "/proc/self/mountinfo", std::size_t{1} << 20).value_or("");
    std::vector<Disk> disks;
    std::vector<std::string_view> numbers;
    std::string_view rest = text;
    while (!rest.empty() && disks.size() < 64) {
        auto line = take(rest, '\n');
        take_word(line);
        take_word(line);
        const auto number = take_word(line);
        take_word(line);
        const auto folder = take_word(line);
        const auto separator = line.find(" - ");
        if (separator == std::string_view::npos) {
            continue;
        }
        line.remove_prefix(separator + 3);
        const auto file_system = take_word(line);
        const auto device = take_word(line);
        const bool local = (device.starts_with("/dev/") && !device.starts_with("/dev/loop") &&
                            !file_system.starts_with("fuse.")) ||
                           file_system == "zfs" || file_system == "bcachefs";
        // The same disk can be in several places. The first one is the main one.
        if (!local || std::ranges::contains(numbers, number) ||
            std::ranges::contains(disks, unescape(device), &Disk::device)) {
            continue;
        }
        Disk disk{.folder = unescape(folder),
                  .device = unescape(device),
                  .file_system = std::string(file_system)};
        // A drive that is gone hangs here, for example below a network folder.
        const auto path = root_ + disk.folder;
        const auto found = Errand::find_out(path, [&]() -> Found {
            struct statvfs space{};
            return statvfs(path.c_str(), &space) == 0
                       ? std::string(reinterpret_cast<const char *>(&space), sizeof(space))
                       : "";
        });
        if (!found) {
            const auto old = std::ranges::find(now_.disks, disk.folder, &Disk::folder);
            if (old != now_.disks.end() && old->device == disk.device) {
                numbers.push_back(number);
                disks.push_back(*old);
            }
            continue;
        }
        struct statvfs space{};
        if (found->size() != sizeof(space)) {
            continue;
        }
        std::memcpy(&space, found->data(), sizeof(space));
        if (space.f_blocks == 0) {
            continue;
        }
        const std::uint64_t block = space.f_frsize;
        disk.total = space.f_blocks * block;
        disk.used = (space.f_blocks - std::min(space.f_bfree, space.f_blocks)) * block;
        disk.available = space.f_bavail * block;
        const auto usable = disk.used + disk.available;
        disk.percent = usable == 0
                           ? 0
                           : static_cast<int>(std::ceil(100.0 * static_cast<double>(disk.used) /
                                                        static_cast<double>(usable)));
        numbers.push_back(number);
        disks.push_back(std::move(disk));
    }
    set(Metric::disks, now_.disks, std::move(disks));
}

void System::find_thermometer() {
    // The best one first. acpitz is somewhere on the board.
    constexpr std::array<std::string_view, 5> chips{"k10temp", "zenpower", "coretemp",
                                                    "cpu_thermal", "acpitz"};
    const auto folder = root_ + "/sys/class/hwmon/";
    std::size_t best = chips.size();
    now_.thermometer.reset();
    for (const auto &name : names_in(folder)) {
        const auto chip = std::ranges::find(chips, read_word(folder + name + "/name"));
        const auto rank = static_cast<std::size_t>(chip - chips.begin());
        // The first sensor is for the whole processor. Older ones from Intel
        // have only those of the cores, which start at 2.
        for (int i = 1; rank < best && i <= 16; ++i) {
            const auto path = folder + name + "/temp" + std::to_string(i) + "_input";
            if (Fd file(open(path.c_str(), O_RDONLY | O_CLOEXEC)); file) {
                best = rank;
                now_.thermometer = std::move(file);
            }
        }
    }
}

void System::measure_temperature(bool first) {
    // It is gone after some kinds of sleep, and comes back as another file.
    if (first || !now_.thermometer) {
        find_thermometer();
    }
    std::optional<int> value;
    if (now_.thermometer) {
        const auto text = read_again(now_.thermometer, {}, 32);
        if (!text.empty()) {
            value = static_cast<int>(std::lround(number<double>(text) / 1000));
        }
    }
    set(Metric::temperature, now_.temperature, value);
}

void System::find_sensors() {
    const auto folder = root_ + "/sys/class/hwmon/";
    for (const auto &name : names_in(folder)) {
        const auto chip = read_word(folder + name + "/name");
        if (chip == "drivetemp") {
            continue;
        }
        for (const auto &file : names_in(folder + name)) {
            if (file.starts_with("temp") && file.ends_with("_input") &&
                now_.sensor_files.size() < 128) {
                const auto path = folder + name + '/' + file;
                const auto label = path.substr(0, path.size() - 5) + "label";
                now_.sensor_files.emplace_back(path, Sensor{chip, read_word(label)});
            }
        }
    }
}

void System::measure_sensors() {
    std::vector<Sensor> sensors;
    std::string_view chip;
    bool asleep = false;
    for (const auto &[path, sensor] : now_.sensor_files) {
        const auto folder = std::string_view(path).substr(0, path.rfind('/'));
        if (folder != chip) {
            chip = folder;
            asleep = sleeps(read_word(std::string(folder) + "/device/power/runtime_status"));
        }
        if (asleep) {
            continue;
        }
        // Some are there but have nothing to say.
        if (const auto text = read_word(path); !text.empty()) {
            sensors.push_back(sensor);
            sensors.back().celsius = number<double>(text) / 1000;
        }
    }
    set(Metric::sensors, now_.sensors, std::move(sensors));
}

void System::find_cards() {
    const auto folder = root_ + "/sys/class/drm/";
    for (const auto &name : names_in(folder)) {
        if (!name.starts_with("card") || name.contains('-')) {
            continue;
        }
        Card card{.folder = folder + name + "/device/", .busy = {}, .power = {}};
        card.busy.reset(open((card.folder + busy_file).c_str(), O_RDONLY | O_CLOEXEC));
        if (card.busy) {
            now_.cards.push_back(std::move(card));
        }
    }
}

void System::measure_gpu() {
    std::optional<int> busiest;
    for (auto &card : now_.cards) {
        // Reading the load would switch the card on.
        const bool off = sleeps(read_again(card.power, card.folder + "power/runtime_status", 32));
        // This fails while a card starts again after a problem.
        const auto text = off ? "0" : read_again(card.busy, card.folder + busy_file, 32);
        if (!text.empty()) {
            busiest = std::max(busiest.value_or(0), std::clamp(number<int>(text), 0, 100));
        }
    }
    set(Metric::gpu, now_.gpu, busiest);
}

} // namespace minnow
