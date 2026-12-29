#pragma once

#include "base/loop.hpp"
#include "base/signal.hpp"
#include "gpu/gpu.hpp"
#include "gpu/live_window.hpp"
#include "gpu/window.hpp"
#include "ui/tree.hpp"
#include "wayland/connection.hpp"
#include "wayland/window.hpp"

#include <functional>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace minnow::shell {

// The GPU as all windows share it. A window only asks for this when it shows
// something that needs the GPU, so most configs never have one.
class Graphics {
  public:
    // given_up: windows have to be drawn again without the GPU.
    Graphics(wayland::Connection &connection, gpu::Gpu::Options options,
             std::function<void()> given_up);

    gpu::Gpu &gpu() noexcept { return gpu_; }
    gpu::Sharing &sharing() noexcept { return sharing_; }

    // Why there is no GPU, or empty. After that, every element that needs it shows its
    // fallback until start_over().
    bool loaded() const noexcept { return gpu_.loaded(); }
    const std::string &problem() const noexcept { return problem_; }
    // The config was loaded again.
    void start_over();
    // What the config says about it.
    void use(const gpu::Settings &settings);

    // A picture of another window for every element that shows it, so that the compositor
    // copies the window only once. `changed` tells each of them.
    struct Live {
        Live(gpu::Sharing &sharing, const std::string &name, gpu::Reason reason)
            : window(name), live(sharing, name, std::move(reason), [this] { changed.emit(); }) {}
        std::string window;
        Signal<> changed;
        gpu::LiveWindow live;
    };
    std::shared_ptr<Live> live(std::string_view window, gpu::Reason reason);

  private:
    gpu::Gpu gpu_;
    gpu::Sharing sharing_; // goes first
    std::string problem_;
    std::optional<gpu::Settings> settings_;
    Loop::Timer tell_; // because a window can give up in the middle of a frame
    std::vector<std::weak_ptr<Live>> lives_;
    Signal<const Error &>::Listener given_up_;
};

// Draws what only the GPU can, for one window.
class WindowEffects final : public ui::Effects {
  public:
    // complain: a shader of the config has a mistake. place: "bar.lua:12".
    using Complain = std::function<void(std::string_view place, std::string message)>;
    WindowEffects(Graphics &graphics, ui::Context &context, wayland::Window &window,
                  gpu::Reason reason, Complain complain);
    // Gives the window back to the CPU, and lets go of the driver.
    ~WindowEffects() override;
    WindowEffects(const WindowEffects &) = delete;
    WindowEffects &operator=(const WindowEffects &) = delete;

    // Draws a frame. False if that has to be done on the CPU.
    bool paint(ui::Tree &tree, std::span<const paint::Area> areas);
    // Forgets windows that are not shown any more.
    void tidy();

  private:
    Drawn shader(ui::Node &node, const paint::Rect &rect, const paint::Corners &corners,
                 const Shader &shader) override;
    void blur(const paint::Rect &rect, const paint::Corners &corners, float deviation) override;
    Live live(ui::Node &node, std::string_view window) override;
    void live(const Live &live, const paint::Rect &rect, const paint::Corners &corners,
              float opacity) override;

    struct Preview {
        ui::Handle element;
        std::string window{};
        std::shared_ptr<Graphics::Live> live{};
        Signal<>::Listener changed{};
    };
    Graphics &graphics_;
    ui::Context &context_;
    wayland::Window &window_;
    Complain complain_;
    gpu::WindowBuffers *buffers_; // belongs to the window
    gpu::Canvas *canvas_ = nullptr;
    std::vector<Preview> previews_;
};

} // namespace minnow::shell
