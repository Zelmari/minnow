#include "wayland/output.hpp"

#include "base/limits.hpp"

#include <algorithm>
#include <cmath>

namespace minnow::wayland {

struct Connection::Internal::Output::Events {
    static void geometry(Output &self, std::int32_t x, std::int32_t y, std::int32_t, std::int32_t,
                         std::int32_t, const char *make, const char *model,
                         std::int32_t transform) {
        if (!self.described) {
            self.pending.x = x;
            self.pending.y = y;
        }
        self.make = cut(make, limits::name);
        self.model = cut(model, limits::name);
        self.transform = transform;
    }
    static void mode(Output &self, std::uint32_t flags, std::int32_t width, std::int32_t height,
                     std::int32_t refresh) {
        if ((flags & WL_OUTPUT_MODE_CURRENT) != 0) {
            self.mode = {width, height};
            self.pending.refresh_rate = std::max(refresh, 0) / 1000.0;
        }
    }
    static void done(Output &self) {
        // Without the logical size this is only the first half.
        if (self.details == nullptr || self.described) {
            self.publish();
        }
    }
    static void scale(Output &self, std::int32_t factor) { self.whole_scale = std::max(factor, 1); }
    static void name(Output &self, const char *name) {
        self.pending.name = cut(name, limits::name);
    }
    static void description(Output &self, const char *description) {
        self.pending.description = cut(description, limits::name);
    }

    static void position(Output &self, std::int32_t x, std::int32_t y) {
        self.pending.x = x;
        self.pending.y = y;
    }
    static void size(Output &self, std::int32_t width, std::int32_t height) {
        self.pending.size = {width, height};
        self.described = true;
    }
    static void details_done(Output &self) {
        if (zxdg_output_v1_get_version(self.details.get()) < 3) {
            self.publish();
        }
    }

    static constexpr wl_output_listener output{
        .geometry = Callback<geometry>::call,
        .mode = Callback<mode>::call,
        .done = Callback<done>::call,
        .scale = Callback<scale>::call,
        .name = Callback<name>::call,
        .description = Callback<description>::call,
    };
    static constexpr zxdg_output_v1_listener details{
        .logical_position = Callback<position>::call,
        .logical_size = Callback<size>::call,
        .done = Callback<details_done>::call,
        .name = Callback<name>::call,
        .description = Callback<description>::call,
    };
};

Connection::Internal::Output::Output(Internal &internal, std::uint32_t global, wl_output *output)
    : internal(internal), global(global), output(output) {
    pending.output = output;
    // Compositors older than wl_output version 4 may not send one.
    pending.name = "monitor-" + std::to_string(global);
    wl_output_add_listener(output, &Events::output, this);
    describe();
}

void Connection::Internal::Output::describe() {
    if (auto *manager = internal.manager<zxdg_output_manager_v1>()) {
        details.reset(zxdg_output_manager_v1_get_xdg_output(manager, output.get()));
        zxdg_output_v1_add_listener(details.get(), &Events::details, this);
    }
}

void Connection::Internal::Output::publish() {
    const bool sideways = (transform & 1) != 0;
    pending.rotation = (transform & 3) * 90;
    pending.flipped = (transform & 4) != 0;
    pending.pixels = sideways ? Size{mode.height, mode.width} : mode;
    if (pending.description.empty()) {
        pending.description = cut(make + " " + model, limits::name);
    }
    if (!described) {
        pending.scale = whole_scale;
        pending.size = {pending.pixels.width / whole_scale, pending.pixels.height / whole_scale};
    } else if (!pending.size.empty() && !pending.pixels.empty()) {
        // The logical size is rounded, so the longer side is more exact. Scales
        // are multiples of 1/120 in the protocol for windows.
        const bool wide = pending.size.width >= pending.size.height;
        const double exact = wide ? double(pending.pixels.width) / pending.size.width
                                  : double(pending.pixels.height) / pending.size.height;
        pending.scale = std::max(std::round(exact * 120), 1.0) / 120;
    }

    auto &connection = internal.connection;
    if (published == nullptr) {
        published = connection.monitors_.emplace_back(std::make_unique<Monitor>(pending)).get();
        connection.on_monitor_added.emit(*published);
    } else if (*published != pending) {
        *published = pending;
        for (auto *window : internal.windows) {
            window->guess_scale();
        }
        connection.on_monitor_changed.emit(*published);
    }
}

void Connection::Internal::Output::remove() {
    // First from the list, so that nobody opens a new window on it.
    auto &monitors = internal.connection.monitors_;
    const auto found = std::ranges::find(monitors, published, &std::unique_ptr<Monitor>::get);
    const auto monitor = found == monitors.end() ? nullptr : std::move(*found);
    if (monitor != nullptr) {
        monitors.erase(found);
    }
    // A copy, because hiding one may hide others.
    for (auto *window : std::vector(internal.windows)) {
        if (std::ranges::contains(internal.windows, window)) {
            window->monitor_removed(output.get());
        }
    }
    internal.deliver_closed();
    if (monitor != nullptr) {
        internal.connection.on_monitor_removed.emit(*monitor);
    }
}

} // namespace minnow::wayland
