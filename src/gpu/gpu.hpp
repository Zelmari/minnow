#pragma once

#include "base/error.hpp"
#include "base/loop.hpp"
#include "base/signal.hpp"
#include "gpu/device.hpp"

#include <chrono>
#include <cstdint>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <vector>

// Loads the graphics driver when something needs it, and unloads it after a while
// without use. A driver costs more memory than the rest of a simple bar, so nothing
// else in Minnow may link to EGL, OpenGL or GBM.
//
//     Gpu gpu(loop);
//     Gpu::Use use = gpu.use({Feature::shader, "bar.lua:12"});
//     if (Result<Device *> device = use.device()) { ... }   // loads it now
namespace minnow::gpu {

// Everything that needs the GPU. The rest is drawn on the CPU.
enum class Feature : std::uint8_t {
    shader,
    blur,        // inside of a window; behind it, the compositor does that
    live_window, // showing another window while it changes
};
// "a shader", "blur inside a window" ...
std::string_view describe(Feature feature) noexcept;

struct Reason {
    Feature feature;
    std::string place{}; // in the config, such as "bar.lua:12", if known
    bool operator==(const Reason &) const = default;
};
// "a shader (bar.lua:12) and blur inside a window (menu.lua:3)". Empty for none.
std::string explain(std::span<const Reason> reasons);

class Gpu {
  public:
    struct Options {
        std::string module = default_module();
        // How long to keep the driver after its last use.
        Loop::Duration quiet = std::chrono::seconds(30);
        DeviceOptions device{};
    };

    explicit Gpu(Loop &loop, Options options);
    explicit Gpu(Loop &loop) : Gpu(loop, Options{}) {}
    // Every Use must be gone, and everything that came from its device.
    ~Gpu();
    Gpu(const Gpu &) = delete;
    Gpu &operator=(const Gpu &) = delete;

    // Keeps the driver loaded, once device() was called.
    class Use {
      public:
        Use() noexcept = default;
        Use(Use &&other) noexcept;
        Use &operator=(Use &&other) noexcept;
        ~Use();
        // Loads the driver if necessary, which takes a moment. If that fails, or after
        // the GPU was lost, draw on the CPU. Do not keep the pointer.
        Result<Device *> device();
        // Whether this keeps the driver loaded.
        bool active() const noexcept { return load_ != 0; }

      private:
        friend Gpu;
        Use(Gpu &gpu, Reason reason) : gpu_(&gpu), reason_(std::move(reason)) {}
        Gpu *gpu_ = nullptr;
        Reason reason_;
        // Which time the driver was loaded, 0 for not at all.
        int load_ = 0;
    };
    // Costs nothing by itself.
    Use use(Reason reason) { return {*this, std::move(reason)}; }

    bool loaded() const noexcept { return device_ != nullptr; }
    // Why the driver is loaded, or was the last time. What asked first comes first.
    std::span<const Reason> reasons() const noexcept { return reasons_; }

    // Tell it when a frame failed. If the GPU is lost, everybody hears of it.
    void check();
    // The driver has reset the GPU, or it is gone. All pictures and shaders are
    // worthless. Drop them and their Use, and draw on the CPU. A new Use may get the
    // GPU back, unless this happens again and again.
    Signal<const Error &> on_lost;
    // Forgets how often the GPU was lost, for example after the config was changed.
    void forgive() noexcept { losses_ = 0; }

    // How long the driver stays after its last use. Longer than in the options, if it
    // was loaded again soon after it was unloaded.
    Loop::Duration quiet_time() const noexcept { return quiet_time_; }

    // Which GPU to load, so that the compositor can use the same pictures.
    void prefer(dev_t device) noexcept { options_.device.device = device; }

    // Next to the program, for builds that are not installed, or where it is installed.
    static std::string default_module();

  private:
    Result<Device *> load(Use &use);
    void drop(Use &use) noexcept;
    void unload() noexcept;

    Options options_;
    void *library_ = nullptr;
    std::unique_ptr<Device> device_;
    std::vector<Reason> reasons_;
    Loop::Timer quiet_, tell_;
    Loop::Duration quiet_time_;
    Loop::Clock::time_point unloaded_{};
    int users_ = 0;
    int load_ = 0; // counts up each time
    int losses_ = 0;
    bool lost_ = false;
};

} // namespace minnow::gpu
