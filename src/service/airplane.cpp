#include "service/airplane.hpp"

#include "service/set_field.hpp"

#include <algorithm>
#include <cerrno>
#include <fcntl.h>
#include <linux/rfkill.h>
#include <sys/epoll.h>
#include <unistd.h>

namespace minnow {

bool Airplane::available() {
    read(available_field);
    return available_;
}

bool Airplane::enabled() {
    read(enabled_field);
    return enabled_;
}

void Airplane::start() {
    // The kernel first sends all radios there are, then every change.
    device_.reset(open(paths_.device.c_str(), O_RDONLY | O_NONBLOCK | O_CLOEXEC));
    if (!device_) {
        return;
    }
    if (auto watch = loop_.watch(device_.get(), EPOLLIN, [this](std::uint32_t) { receive(); })) {
        watch_ = std::move(*watch);
        receive();
    }
}

void Airplane::stop() noexcept {
    watch_ = {};
    device_.reset();
    radios_.clear();
    update();
}

void Airplane::receive() {
    rfkill_event event{};
    ssize_t size = 0;
    while ((size = ::read(device_.get(), &event, sizeof(event))) == sizeof(event)) {
        if (event.type != RFKILL_TYPE_WLAN && event.type != RFKILL_TYPE_BLUETOOTH &&
            event.type != RFKILL_TYPE_WWAN) {
            continue;
        }
        std::erase_if(radios_, [&](const Radio &radio) { return radio.id == event.idx; });
        if (event.op != RFKILL_OP_DEL) {
            radios_.push_back({event.idx, event.soft != 0 || event.hard != 0});
        }
    }
    if (size >= 0 || errno != EAGAIN) {
        // It cannot be read any more, and would wake us forever.
        watch_ = {};
    }
    update();
}

void Airplane::update() {
    set_field(*this, available_field, available_, !radios_.empty());
    set_field(*this, enabled_field, enabled_,
              !radios_.empty() && std::ranges::all_of(radios_, &Radio::blocked));
}

void Airplane::enable(bool enabled, std::function<void(Result<void>)> done) {
    std::erase_if(running_, [](const Process &process) { return !process.running(); });
    // Writing to the device ourselves could block until every radio has reacted.
    auto process = commands_.start(
        {.arguments = {paths_.command, enabled ? "block" : "unblock", "all"}},
        {.on_exit =
             [done](const Exit &exit) {
                 if (!done) {
                     return;
                 }
                 if (exit.ok()) {
                     done({});
                 } else {
                     done(failure("Could not change airplane mode: " +
                                  (exit.errors.empty() ? "rfkill failed" : exit.errors)));
                 }
             },
         .collect = true,
         .output_limit = 4096,
         .time_limit = std::chrono::seconds(20)});
    if (process) {
        running_.push_back(std::move(*process));
    } else if (done) {
        loop_.defer([done, error = process.error()] { done(std::unexpected(error)); });
    }
}

} // namespace minnow
