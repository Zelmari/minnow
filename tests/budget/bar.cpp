// A bar with a colored box that follows the pointer. The smallest program that
// uses the whole Wayland part. With the argument "shader" the box is a shader, which
// is a reason to load the graphics driver. "software-shader" loads the one that
// draws on the CPU.

#include "base/loop.hpp"
#include "gpu/window.hpp"
#include "wayland/connection.hpp"
#include "wayland/window.hpp"

#include <algorithm>
#include <csignal>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <memory>
#include <optional>
#include <string_view>
#include <vector>

namespace {

using namespace minnow::wayland;
namespace gpu = minnow::gpu;

class Bar final : public WindowOwner {
  public:
    // Without sharing, there is no GPU.
    Bar(Connection &connection, const Monitor &monitor, gpu::Sharing *sharing)
        : window_(connection, *this,
                  {.name = "minnow-demo",
                   .monitor = monitor.name,
                   .anchors = {.top = true, .left = true, .right = true},
                   .size = {0, 32},
                   .reserve = 32}) {
        if (sharing != nullptr) {
            auto buffers = std::make_unique<gpu::WindowBuffers>(
                *sharing, gpu::Reason{gpu::Feature::shader, "bar.cpp"});
            buffers_ = buffers.get();
            window_.set_buffers(std::move(buffers));
        }
        if (const auto shown = window_.show(); !shown) {
            std::fprintf(stderr, "%s\n", shown.error().message.c_str());
        }
    }

    void prepare(Changes &changes) override {
        const auto now = place();
        if (now != box_) {
            changes.damage.add(box_);
            changes.damage.add(now);
            box_ = now;
        }
    }
    void paint(const Frame &frame) override {
        if (auto *canvas = buffers_ != nullptr ? buffers_->canvas() : nullptr) {
            canvas->clear({0, 0, frame.size.width, frame.size.height}, {0x20, 0x24, 0x2c});
            const auto wave = buffers_->shader(
                "vec4 color(vec2 position) { return vec4(position / size, 1, 1); }", "wave.glsl");
            if (wave) {
                canvas->shader({static_cast<float>(box_.x), static_cast<float>(box_.y),
                                static_cast<float>(box_.width), static_cast<float>(box_.height)},
                               {6, 6, 6, 6}, **wave, {}, 1);
            }
            return;
        }
        for (const auto &area : frame.repaint.areas()) {
            for (int y = area.y; y < area.y + area.height; ++y) {
                auto *line = frame.pixels + std::ptrdiff_t{y} * frame.stride;
                std::fill_n(line + area.x, area.width, 0xff20242cU);
                if (y >= box_.y && y < box_.y + box_.height) {
                    const int from = std::max(area.x, box_.x);
                    const int to = std::min(area.x + area.width, box_.x + box_.width);
                    std::fill_n(line + from, std::max(to - from, 0), 0xff4ea1ffU);
                }
            }
        }
    }
    void pointer(const PointerEvent &event) override {
        if (event.kind == PointerEvent::Kind::leave) {
            pointer_.reset();
        } else {
            pointer_ = event.x;
        }
        window_.request_frame();
    }

  private:
    // The box in real pixels, inside of the window, or nothing without the pointer.
    Area place() const {
        const auto size = window_.pixel_size();
        const int side = std::min(size.height * 3 / 4, size.width);
        if (!pointer_ || side <= 0) {
            return {};
        }
        const int x = static_cast<int>(*pointer_ * window_.scale()) - side / 2;
        return {std::clamp(x, 0, size.width - side), (size.height - side) / 2, side, side};
    }

    LayerWindow window_;
    gpu::WindowBuffers *buffers_ = nullptr;
    std::optional<double> pointer_;
    Area box_;
};

} // namespace

int main(int count, char **arguments) {
    const std::string_view what = count > 1 ? arguments[1] : "";
    auto loop = minnow::Loop::create();
    if (!loop) {
        std::fprintf(stderr, "%s\n", loop.error().message.c_str());
        return 1;
    }
    const auto signals =
        minnow::Signals::create(**loop, {SIGTERM, SIGINT}, [&](int) { (*loop)->quit(); });
    auto connection = Connection::connect(**loop);
    if (!connection) {
        std::fprintf(stderr, "%s\n", connection.error().message.c_str());
        return 1;
    }
    const auto problem = (*connection)->on_problem.listen([](const minnow::Error &error) {
        std::fprintf(stderr, "%s\n", error.message.c_str());
    });
    // As in Minnow itself, where only windows that need it use it.
    gpu::Gpu gpu(**loop, {.module = GPU_MODULE, .device = {.software = what == "software-shader"}});
    std::optional<gpu::Sharing> sharing;
    struct Shown {
        const Monitor *monitor;
        std::unique_ptr<Bar> bar;
    };
    std::vector<Shown> bars;
    const auto add = [&](const Monitor &monitor) {
        bars.emplace_back(
            &monitor, std::make_unique<Bar>(**connection, monitor, sharing ? &*sharing : nullptr));
    };
    const auto ready = (*connection)->on_ready.listen([&] {
        if (!what.empty()) {
            sharing.emplace(**connection, gpu);
        }
        for (const auto &monitor : (*connection)->monitors()) {
            add(*monitor);
        }
    });
    const auto added = (*connection)->on_monitor_added.listen(add);
    const auto removed = (*connection)->on_monitor_removed.listen([&](const Monitor &monitor) {
        std::erase_if(bars, [&](const Shown &shown) { return shown.monitor == &monitor; });
    });
    bool lost = false;
    const auto end = (*connection)->on_lost.listen([&](const minnow::Error &error) {
        std::fprintf(stderr, "%s\n", error.message.c_str());
        lost = true;
        (*loop)->quit();
    });
    (*loop)->run();
    bars.clear();
    return lost ? 1 : 0;
}
