// The GPU module with the driver's software renderer, which cannot share pictures by
// itself. Here they are in ordinary memory that the kernel passes on like graphics
// memory, so that windows and compositors can be tested without a graphics card.
#include "base/fd.hpp"
#include "gpu/device.hpp"

#include <algorithm>
#include <cerrno>
#include <dlfcn.h>
#include <fcntl.h>
#include <linux/udmabuf.h>
#include <memory>
#include <span>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <unistd.h>
#include <utility>

namespace {

using namespace minnow;
using namespace minnow::gpu;

Result<Dmabuf> ordinary_memory(int width, int height, std::uint32_t format,
                               std::span<const std::uint64_t> modifiers) {
    const bool rows = modifiers.empty() || std::ranges::contains(modifiers, 0U) ||
                      std::ranges::contains(modifiers, any_modifier);
    if (width <= 0 || height <= 0 || !rows || (format != argb8888 && format != xrgb8888)) {
        return failure("The software renderer has no such pictures");
    }
    const auto stride = (static_cast<std::uint32_t>(width) * 4 + 255) / 256 * 256;
    const auto page = static_cast<std::uint64_t>(sysconf(_SC_PAGESIZE));
    // The renderer writes whole tiles, also below the last row.
    const auto rows_with_tiles = (static_cast<std::uint64_t>(height) + 63) / 64 * 64;
    const std::uint64_t size = (stride * rows_with_tiles + page - 1) / page * page;
    const Fd memory(memfd_create("test-picture", MFD_CLOEXEC | MFD_ALLOW_SEALING));
    if (!memory || ftruncate(memory.get(), static_cast<off_t>(size)) != 0 ||
        fcntl(memory.get(), F_ADD_SEALS, F_SEAL_SHRINK) != 0) {
        return system_failure("Could not get memory for a picture", errno);
    }
    const Fd maker(::open("/dev/udmabuf", O_RDWR | O_CLOEXEC));
    udmabuf_create request{.memfd = static_cast<std::uint32_t>(memory.get()),
                           .flags = UDMABUF_FLAGS_CLOEXEC,
                           .offset = 0,
                           .size = size};
    Dmabuf dmabuf{
        .width = width, .height = height, .format = format, .modifier = 0, .plane_count = 1};
    dmabuf.planes[0].fd.reset(ioctl(maker.get(), UDMABUF_CREATE, &request));
    dmabuf.planes[0].stride = stride;
    if (!dmabuf.planes[0].fd) {
        return system_failure("Could not share memory for a picture", errno);
    }
    return dmabuf;
}

struct Close {
    void operator()(void *library) const noexcept { dlclose(library); }
};
using Library = std::unique_ptr<void, Close>;

// Passes everything on, but for new pictures.
class SoftwareDevice final : public Device {
  public:
    SoftwareDevice(Library library, std::unique_ptr<Device> device) noexcept
        : library_(std::move(library)), device_(std::move(device)) {}
    const std::string &name() const noexcept override { return device_->name(); }
    bool lost() const noexcept override { return device_->lost(); }
    Canvas &canvas() noexcept override { return device_->canvas(); }
    Result<std::unique_ptr<Picture>> create(int width, int height, std::uint32_t format,
                                            std::span<const std::uint64_t> modifiers) override {
        auto memory = ordinary_memory(width, height, format, modifiers);
        if (!memory) {
            return std::unexpected(std::move(memory.error()));
        }
        return device_->open(std::move(*memory));
    }
    Result<std::unique_ptr<Picture>> open(Dmabuf dmabuf) override {
        return device_->open(std::move(dmabuf));
    }
    Result<std::unique_ptr<Shader>> compile(std::string_view source,
                                            std::string_view name) override {
        return device_->compile(source, name);
    }
    std::size_t memory() const noexcept override { return device_->memory(); }
    void trim() noexcept override { device_->trim(); }
    int objects() const noexcept override { return device_->objects(); }

  private:
    Library library_; // goes last
    std::unique_ptr<Device> device_;
};

Result<std::unique_ptr<Device>> open(const DeviceOptions &options) noexcept {
    Library library(dlopen(MINNOW_BUILT_GPU_MODULE, RTLD_NOW | RTLD_LOCAL));
    const auto find = library != nullptr
                          ? reinterpret_cast<ModuleFunction *>(dlsym(library.get(), module_symbol))
                          : nullptr;
    if (find == nullptr) {
        return failure("Could not load " MINNOW_BUILT_GPU_MODULE);
    }
    // Whatever a test asks for, it never gets a graphics card from here.
    DeviceOptions software = options;
    software.software = true;
    auto device = find()->open(software);
    if (!device) {
        return device;
    }
    return std::make_unique<SoftwareDevice>(std::move(library), std::move(*device));
}

} // namespace

extern "C" [[gnu::visibility("default")]] const Module *minnow_gpu_module() {
    static constexpr Module module{module_version, open};
    return &module;
}
