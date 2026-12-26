#include "service/brightness.hpp"

#include "base/files.hpp"
#include "service/set_field.hpp"

#include <algorithm>
#include <array>
#include <cerrno>
#include <charconv>
#include <cmath>
#include <dirent.h>
#include <fcntl.h>
#include <memory>
#include <sys/epoll.h>
#include <sys/stat.h>
#include <unistd.h>

namespace minnow {
namespace {

std::string read_line(const std::string &path) {
    auto text = read_file(path, 256).value_or("");
    while (text.ends_with('\n')) {
        text.pop_back();
    }
    return text;
}

std::optional<std::uint32_t> read_number(const std::string &path) {
    const auto text = read_line(path);
    std::uint32_t value = 0;
    const auto *end = text.data() + text.size();
    const auto parsed = std::from_chars(text.data(), end, value);
    return parsed.ec == std::errc{} && parsed.ptr == end ? std::optional(value) : std::nullopt;
}

Result<void> write_number(const std::string &path, std::uint32_t value) {
    const auto text = std::to_string(value);
    const Fd file(open(path.c_str(), O_WRONLY | O_CLOEXEC));
    if (!file || write(file.get(), text.data(), text.size()) != static_cast<ssize_t>(text.size())) {
        return system_failure("Could not write " + path, errno);
    }
    return {};
}

// The kernel documents this order: the firmware knows best, the bare hardware least.
int rank_of(std::string_view type) {
    return type == "firmware" ? 0 : type == "platform" ? 1 : 2;
}

// The light of a monitor belongs to a folder such as "card1-eDP-1".
std::string monitor_of(const std::string &folder) {
    std::array<char, 1024> target;
    const auto size = readlink((folder + "/device").c_str(), target.data(), target.size());
    std::string_view name(target.data(), static_cast<std::size_t>(std::max<ssize_t>(size, 0)));
    name = name.substr(name.rfind('/') + 1);
    const auto dash = name.find('-');
    return name.starts_with("card") && dash != std::string_view::npos
               ? std::string(name.substr(dash + 1))
               : std::string();
}

} // namespace

Brightness::Brightness(Loop &loop, Bus &system, std::string sys, Fd events)
    : loop_(loop), bus_(system), sys_(std::move(sys)), test_events_(std::move(events)) {}

const std::vector<Light> &Brightness::lights() {
    read(lights_field);
    return lights_;
}

std::optional<int> Brightness::monitor() {
    read(monitor_field);
    return monitor_;
}

std::optional<int> Brightness::keyboard() {
    read(keyboard_field);
    return keyboard_;
}

int Brightness::Device::percent() const noexcept {
    // The lowest light of a monitor is 0, even though it is the first step.
    if (!keyboard() && value <= 1 && most > 1) {
        return 0;
    }
    return static_cast<int>(std::lround(100.0 * std::min(value, most) / most));
}

std::uint32_t Brightness::Device::steps(double percent) const noexcept {
    const double part = std::clamp(percent, 0.0, 100.0) / 100;
    const auto result = static_cast<std::uint32_t>(std::lround(part * most));
    return part > 0 || !keyboard() ? std::max(result, 1U) : result;
}

void Brightness::start() {
    // Listen first, so that no change is missed.
    if (auto events = DeviceEvents::listen(
            loop_, {"backlight", "leds"}, [this] { scan(); },
            Fd(test_events_ ? dup(test_events_.get()) : -1))) {
        events_ = std::move(*events);
    } else if (on_problem) {
        on_problem(events.error());
    }
    scan();
}

void Brightness::stop() noexcept {
    events_ = {};
    devices_.clear();
    lights_.clear();
    monitor_.reset();
    keyboard_.reset();
}

void Brightness::scan() {
    std::vector<Device> found;
    add_devices("backlight", found);
    add_devices("leds", found);
    std::ranges::sort(found, [](const Device &a, const Device &b) {
        return std::tuple(a.keyboard(), a.rank, std::string_view(a.name)) <
               std::tuple(b.keyboard(), b.rank, std::string_view(b.name));
    });
    devices_ = std::move(found);
    read_values();
}

void Brightness::add_devices(const char *kind, std::vector<Device> &found) {
    const auto folder = sys_ + "/class/" + kind;
    const std::unique_ptr<DIR, decltype([](DIR *dir) { closedir(dir); })> entries(
        opendir(folder.c_str()));
    while (const auto *entry = entries ? readdir(entries.get()) : nullptr) {
        const std::string_view name(entry->d_name);
        if (name.starts_with('.') || found.size() >= 64 ||
            // Other lights are for keys such as caps lock.
            (std::string_view(kind) == "leds" && !name.contains("kbd_backlight"))) {
            continue;
        }
        Device device;
        device.kind = kind;
        device.name = name;
        device.folder = folder + '/' + device.name;
        struct stat info{};
        if (stat(device.folder.c_str(), &info) == 0) {
            device.number = {info.st_dev, info.st_ino};
        }
        device.most = read_number(device.folder + "/max_brightness").value_or(0);
        // A driver that is loaded again can bring another light with the same name.
        const auto known = std::ranges::find_if(devices_, [&](const Device &old) {
            return old.kind == kind && old.name == name && old.number == device.number &&
                   old.most == device.most;
        });
        if (known != devices_.end()) {
            found.push_back(std::move(*known));
            devices_.erase(known);
            continue;
        }
        if (device.most == 0) {
            continue;
        }
        if (device.keyboard()) {
            watch_keys(device);
        } else {
            device.rank = rank_of(read_line(device.folder + "/type"));
            device.monitor = monitor_of(device.folder);
        }
        found.push_back(std::move(device));
    }
}

void Brightness::watch_keys(Device &device) {
    device.changed.reset(open((device.folder + "/brightness_hw_changed").c_str(),
                              O_RDONLY | O_CLOEXEC | O_NONBLOCK));
    if (!device.changed) {
        return;
    }
    // The kernel reports a change until the file is read again.
    const auto drain = [fd = device.changed.get()] {
        std::array<char, 32> text;
        static_cast<void>(pread(fd, text.data(), text.size(), 0));
    };
    drain();
    auto watch = loop_.watch(device.changed.get(), EPOLLPRI, [this, drain](std::uint32_t) {
        drain();
        read_values();
    });
    if (watch) {
        device.watch = std::move(*watch);
    } else {
        device.changed.reset();
    }
}

void Brightness::read_values() {
    for (auto &device : devices_) {
        if (!device.busy()) {
            device.value = read_number(device.folder + "/brightness").value_or(device.value);
        }
    }
    show();
    // The last change is done, or its device is gone.
    if (std::ranges::none_of(devices_, &Device::busy)) {
        hold_ = {};
    }
}

void Brightness::show() {
    std::vector<Light> lights;
    std::optional<int> monitor, keyboard;
    for (const auto &device : devices_) {
        lights.push_back({device.name, device.keyboard(), device.monitor, device.percent()});
        auto &first = device.keyboard() ? keyboard : monitor;
        if (!first) {
            first = device.percent();
        }
    }
    set_field(*this, lights_field, lights_, std::move(lights));
    set_field(*this, monitor_field, monitor_, monitor);
    set_field(*this, keyboard_field, keyboard_, keyboard);
}

Result<void> Brightness::set_monitor(double percent, std::string_view name) {
    return set(false, name, percent, false);
}

Result<void> Brightness::set_keyboard(double percent, std::string_view name) {
    return set(true, name, percent, false);
}

Result<void> Brightness::change_monitor(double percent, std::string_view name) {
    return set(false, name, percent, true);
}

Result<void> Brightness::change_keyboard(double percent, std::string_view name) {
    return set(true, name, percent, true);
}

Result<void> Brightness::set(bool keyboard, std::string_view name, double percent, bool relative) {
    if (!std::isfinite(percent)) {
        return failure("The brightness has to be a number from 0 to 100", EINVAL);
    }
    Hold hold(*this);
    const auto device = std::ranges::find_if(devices_, [&](const Device &item) {
        return item.keyboard() == keyboard && (name.empty() || item.name == name);
    });
    if (device == devices_.end()) {
        return failure(!name.empty() ? "There is no light called " + std::string(name)
                       : keyboard
                           ? "This keyboard has no light that can be changed"
                           : "This computer has no built-in monitor whose light can be changed",
                       ENODEV);
    }
    auto value = device->steps(relative ? 100.0 * device->value / device->most + percent : percent);
    if (relative && value == device->value && percent != 0) {
        const std::uint32_t least = keyboard ? 0 : 1;
        value = percent > 0 ? std::min(value + 1, device->most) : std::max(value, least + 1) - 1;
    }
    if (value == device->value && !device->busy()) {
        return {};
    }
    device->value = value;
    device->wanted = value;
    hold_ = std::move(hold);
    show();
    if (!device->call) {
        send(*device);
    }
    return {};
}

void Brightness::send(Device &device) {
    const auto value = *std::exchange(device.wanted, std::nullopt);
    // logind lets the user of the session do this. "auto" is that session.
    auto message = bus_.method("org.freedesktop.login1", "/org/freedesktop/login1/session/auto",
                               "org.freedesktop.login1.Session", "SetBrightness")
                       .add("ssu", device.kind.c_str(), device.name.c_str(), value);
    device.call = bus_.call(
        std::move(message), Bus::quick,
        [this, name = device.name, folder = device.folder, value](const Bus::Reply &reply) {
            Result<void> result;
            if (!reply && !(result = write_number(folder + "/brightness", value))) {
                result =
                    failure("Could not change the light of " + name + ": " + reply.error().message);
            }
            finished(name, result);
        });
}

void Brightness::finished(const std::string &name, const Result<void> &result) {
    const auto device = std::ranges::find(devices_, name, &Device::name);
    if (device != devices_.end()) {
        device->call.reset();
        if (device->wanted) {
            send(*device);
        }
    }
    if (!result && on_problem) {
        on_problem(result.error());
    }
    read_values();
}

} // namespace minnow
