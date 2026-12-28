#include "wayland/keep_awake.hpp"

#include "wayland/internal.hpp"

#include <algorithm>

namespace minnow::wayland {
namespace {

// Before the window is shown again. A compositor may close each one at once.
constexpr auto pause = std::chrono::seconds(1);

} // namespace

KeepAwake::KeepAwake(Connection &connection)
    : connection_(connection), window_(connection, *this,
                                       {.name = "minnow-keep-awake",
                                        .layer = Layer::overlay,
                                        .anchors = {.top = true, .left = true},
                                        .size = {1, 1},
                                        .reserve = -1}),
      retry_(connection.loop(), [this] { show(); }),
      inhibit_(connection.loop(), [this] { inhibit(); }) {
    window_.set_input_area(std::vector<Area>());
    monitor_added_ = connection.on_monitor_added.listen([this](const Monitor &) {
        if (!retry_.running()) {
            show();
        }
    });
}

KeepAwake::~KeepAwake() = default;

Result<std::unique_ptr<KeepAwake>> KeepAwake::create(Connection &connection) {
    for (const auto protocol : {Protocol::idle_inhibit, Protocol::layer_shell}) {
        if (!connection.supports(protocol)) {
            return connection.internal().missing("Keeping the computer awake", protocol);
        }
    }
    std::unique_ptr<KeepAwake> result(new KeepAwake(connection));
    result->show();
    return result;
}

void KeepAwake::show() {
    auto *manager = connection_.internal().manager<zwp_idle_inhibit_manager_v1>();
    // Without a monitor there is nothing to show it on, but one may come.
    if (inhibitor_ || manager == nullptr || connection_.monitors().empty()) {
        return;
    }
    (void)window_.show();
}

// Sway looks only once, when it is made, whether the window of an inhibitor can be seen.
// So it comes after the first frame, which the window commits after prepare().
void KeepAwake::inhibit() {
    auto *manager = connection_.internal().manager<zwp_idle_inhibit_manager_v1>();
    if (!inhibitor_ && manager != nullptr && window_.visible()) {
        inhibitor_.reset(zwp_idle_inhibit_manager_v1_create_inhibitor(manager, window_.surface()));
    }
}

void KeepAwake::prepare(Changes &changes) {
    changes.solid = 0;
    if (!inhibitor_) {
        inhibit_.start({});
    }
}

// Only for compositors without buffers of a single color.
void KeepAwake::paint(const Frame &frame) {
    for (int y = 0; y < frame.size.height; ++y) {
        std::fill_n(frame.pixels + std::ptrdiff_t{y} * frame.stride, frame.size.width, 0U);
    }
}

void KeepAwake::closed() {
    inhibitor_.reset();
    inhibit_.stop();
    retry_.start(pause);
}

} // namespace minnow::wayland
