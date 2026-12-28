#include "gpu/module/egl.hpp"

#include <exception>

namespace {

using namespace minnow;

Result<std::unique_ptr<gpu::Device>> open(const gpu::DeviceOptions &options) noexcept {
    try {
        return gpu::GlDevice::open(options);
    } catch (const std::exception &error) {
        return failure(std::string("The graphics driver could not be used: ") + error.what());
    }
}

} // namespace

extern "C" [[gnu::visibility("default")]] const minnow::gpu::Module *minnow_gpu_module() {
    static constexpr gpu::Module module{gpu::module_version, open};
    return &module;
}
