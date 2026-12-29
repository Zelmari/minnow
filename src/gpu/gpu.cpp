#include "gpu/gpu.hpp"

#include <algorithm>
#include <array>
#include <cassert>
#include <dlfcn.h>
#include <malloc.h>
#include <sys/prctl.h>
#include <unistd.h>
#include <utility>

namespace minnow::gpu {
namespace {

using namespace std::chrono_literals;

// Loading a driver takes a few bytes of a small reserve that every process has for
// variables of threads, and unloading does not give them back. Without any left, the
// driver never starts again, which took 195 times with Mesa. So from some time on it
// is only closed.
constexpr int most_loads = 16;

std::string last_error() {
    // NOLINTNEXTLINE(concurrency-mt-unsafe): glibc keeps the message for each thread.
    const char *message = dlerror();
    return message != nullptr ? message : "unknown error";
}

} // namespace

Loop::Duration to_duration(float seconds) noexcept {
    return std::chrono::duration_cast<Loop::Duration>(std::chrono::duration<double>(seconds));
}

std::string Gpu::default_module() {
    std::array<char, 4096> program{};
    const ssize_t length = readlink("/proc/self/exe", program.data(), program.size());
    std::string near(program.data(), static_cast<std::size_t>(std::max<ssize_t>(length, 0)));
    // As in a build folder: src/shell/minnow and src/gpu/minnow-gpu.so.
    for (int i = 0; i < 2; i++) {
        near.erase(std::min(near.rfind('/'), near.size()));
    }
    near += "/gpu/" MINNOW_GPU_MODULE;
    return access(near.c_str(), R_OK) == 0 ? near : MINNOW_LIBRARIES "/" MINNOW_GPU_MODULE;
}

Gpu::Gpu(Loop &loop, Options options)
    : options_(std::move(options)), quiet_(loop, [this] { unload(); }),
      tell_(loop,
            [this] {
                on_lost.emit(Error{"The graphics driver has reset the GPU, which was used for " +
                                   explain(reasons_)});
            }),
      quiet_time_(options_.quiet) {}

Gpu::~Gpu() {
    assert(users_ == 0);
    opened_ = 0; // so that nothing stays
    unload();
}

Gpu::Use::Use(Use &&other) noexcept
    : gpu_(std::exchange(other.gpu_, nullptr)), reason_(std::move(other.reason_)),
      load_(std::exchange(other.load_, 0)) {}

Gpu::Use &Gpu::Use::operator=(Use &&other) noexcept {
    if (this != &other) {
        if (gpu_ != nullptr) {
            gpu_->drop(*this);
        }
        gpu_ = std::exchange(other.gpu_, nullptr);
        reason_ = std::move(other.reason_);
        load_ = std::exchange(other.load_, 0);
    }
    return *this;
}

Gpu::Use::~Use() {
    if (gpu_ != nullptr) {
        gpu_->drop(*this);
    }
}

Result<Device *> Gpu::Use::device() {
    if (gpu_ == nullptr) {
        return failure("Nothing asks for the GPU");
    }
    return gpu_->load(*this);
}

Result<Device *> Gpu::load(Use &use) {
    if (use.load_ != 0) {
        if (use.load_ == load_ && !lost_) {
            return device_.get();
        }
        return failure("The GPU was reset");
    }
    if (losses_ >= options_.most_losses) {
        return failure(
            "The GPU was reset " + std::to_string(losses_) +
            " times, so Minnow does not use it any more. The last time it was used for " +
            explain(reasons_));
    }
    if (lost_) {
        // Others still have to let go of it.
        return failure("The GPU was reset");
    }
    if (device_ == nullptr) {
        // Drivers have many threads. If each gets memory of its own, much of it is never
        // given back.
        mallopt(M_ARENA_MAX, 1);
        // Mesa maps 10 MiB for code each time it is loaded, and never gives it back. With
        // huge pages, the few bytes it uses of that take 2 MiB each time.
        prctl(PR_SET_THP_DISABLE, 1, 0, 0, 0);
        // Nothing of the module may be left when it is unloaded, and its names are of
        // no use to others.
        if (library_ == nullptr) {
            library_ = dlopen(options_.module.c_str(), RTLD_NOW | RTLD_LOCAL);
            if (library_ == nullptr) {
                return failure("Could not load the graphics driver: " + last_error());
            }
            opened_++;
        }
        const auto find =
            reinterpret_cast<ModuleFunction *>(dlsym(library_, module_symbol)); // null if missing
        const Module *module = find != nullptr ? find() : nullptr;
        auto opened = module == nullptr ? failure(options_.module + " is not a part of Minnow")
                      : module->version != module_version
                          ? failure(options_.module + " belongs to another version of Minnow (" +
                                    std::string(module->version) + "). Restart Minnow")
                          : module->open(options_.device);
        if (!opened) {
            unload();
            return std::unexpected(std::move(opened.error()));
        }
        device_ = std::move(*opened);
        // Something that is drawn once a minute should not load it every time.
        quiet_time_ =
            load_ > 0 && Loop::Clock::now() - unloaded_ < 4 * quiet_time_
                ? std::min(4 * quiet_time_, std::max(options_.longest_quiet, options_.quiet))
                : options_.quiet;
        reasons_.clear();
        load_++;
    }
    quiet_.stop();
    users_++;
    use.load_ = load_;
    if (std::ranges::find(reasons_, use.reason_) == reasons_.end()) {
        reasons_.push_back(use.reason_);
    }
    return device_.get();
}

void Gpu::drop(Use &use) noexcept {
    if (use.load_ == 0) {
        return;
    }
    use.load_ = 0;
    if (--users_ > 0) {
        return;
    }
    if (lost_) {
        unload();
    } else {
        device_->trim();
        quiet_.start(quiet_time_, quiet_time_ / 4);
    }
}

void Gpu::use(const Settings &settings) noexcept {
    options_.quiet = to_duration(settings.unload_after);
    options_.longest_quiet = to_duration(settings.unload_after_at_most);
    options_.most_losses = static_cast<int>(settings.resets);
    options_.device.texture_limit =
        static_cast<std::size_t>(static_cast<double>(settings.texture_memory) * (1 << 20));
    options_.device.shader_size = static_cast<double>(settings.shader_size);
    quiet_time_ = options_.quiet;
    if (quiet_.running()) {
        quiet_.start(quiet_time_, quiet_time_ / 4);
    }
}

void Gpu::check() {
    if (device_ == nullptr || lost_ || !device_->lost()) {
        return;
    }
    lost_ = true;
    losses_++;
    // Not from inside of whatever found out.
    tell_.start(0s);
}

void Gpu::unload() noexcept {
    quiet_.stop();
    tell_.stop();
    // Destroying something of a module that is gone would crash. Keep it instead.
    assert(device_ == nullptr || device_->objects() == 0);
    if (device_ != nullptr && device_->objects() > 0) {
        return;
    }
    device_.reset();
    lost_ = false;
    if (library_ != nullptr) {
        unloaded_ = Loop::Clock::now();
        if (opened_ < most_loads) {
            dlclose(std::exchange(library_, nullptr));
        }
        malloc_trim(0);
    }
}

} // namespace minnow::gpu
