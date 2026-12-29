#pragma once

#include "base/error.hpp"
#include "base/fd.hpp"
#include "gpu/device.hpp"
#include "gpu/module/canvas.hpp"

#include <EGL/egl.h>
#include <EGL/eglext.h>
#include <GLES2/gl2ext.h>
#include <gbm.h>
#include <memory>
#include <span>
#include <string>

namespace minnow::gpu {

class GlDevice final : public Device {
  public:
    static Result<std::unique_ptr<Device>> open(const DeviceOptions &options);
    explicit GlDevice(const DeviceOptions &options) noexcept : canvas_(options) {}
    ~GlDevice() override;

    const std::string &name() const noexcept override { return name_; }
    bool lost() const noexcept override;
    Canvas &canvas() noexcept override { return canvas_; }
    Result<std::unique_ptr<Picture>> create(int width, int height, std::uint32_t format,
                                            std::span<const std::uint64_t> modifiers) override;
    Result<std::unique_ptr<Picture>> open(Dmabuf dmabuf) override;
    Result<std::unique_ptr<Shader>> compile(std::string_view source,
                                            std::string_view name) override;
    std::size_t memory() const noexcept override { return canvas_.memory(); }
    void trim() noexcept override { canvas_.trim(); }
    int objects() const noexcept override { return objects_; }

    // For tests: asks this instead of the driver whether the GPU was reset.
    GLenum(GL_APIENTRY *reset_status)() = nullptr;

  private:
    class Shared;
    class Counted;

    Result<void> open_graphics_card(const std::string &path);
    Result<void> open_software();
    void draw_once_without_huge_pages() noexcept;
    Result<void> start();
    bool has(const char *extension) const;

    std::string name_;
    std::string extensions_; // of the display
    Fd card_;
    gbm_device *gbm_ = nullptr;
    EGLDisplay display_ = EGL_NO_DISPLAY;
    EGLContext context_ = EGL_NO_CONTEXT;
    PFNGLEGLIMAGETARGETTEXTURE2DOESPROC image_to_texture_ = nullptr;
    PFNEGLDUPNATIVEFENCEFDANDROIDPROC fence_to_fd_ = nullptr;
    mutable bool lost_ = false;
    int objects_ = 0;
    GlCanvas canvas_;
};

} // namespace minnow::gpu
