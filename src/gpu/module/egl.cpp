#include "gpu/module/egl.hpp"

#include <algorithm>
#include <array>
#include <cerrno>
#include <cstdio>
#include <fcntl.h>
#include <filesystem>
#include <linux/dma-buf.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <sys/prctl.h>
#include <sys/stat.h>
#include <sys/sysmacros.h>
#include <unistd.h>
#include <utility>
#include <vector>

namespace minnow::gpu {
namespace {

// Extension names must match as a whole.
bool contains(std::string_view list, std::string_view name) {
    for (std::size_t at = 0; (at = list.find(name, at)) != std::string_view::npos;
         at += name.size()) {
        const std::size_t end = at + name.size();
        if ((at == 0 || list[at - 1] == ' ') && (end == list.size() || list[end] == ' ')) {
            return true;
        }
    }
    return false;
}

// Code that the driver generates lives in memory that is writable and executable, and
// belongs to no file.
void no_huge_pages_for_generated_code() noexcept {
    const Fd file(::open("/proc/self/maps", O_RDONLY | O_CLOEXEC));
    if (!file) {
        return;
    }
    std::string maps;
    std::array<char, 4096> buffer{};
    for (ssize_t got = 0; (got = ::read(file.get(), buffer.data(), buffer.size())) > 0;) {
        maps.append(buffer.data(), static_cast<std::size_t>(got));
    }
    // start-end perms offset device inode [path]
    for (std::size_t at = 0; at < maps.size();) {
        const std::size_t end = std::min(maps.find('\n', at), maps.size());
        const std::string_view line(maps.data() + at, end - at);
        at = end + 1;
        unsigned long start = 0, stop = 0, inode = 0;
        std::array<char, 5> perms{};
        int used = 0;
        if (std::sscanf(std::string(line).c_str(), "%lx-%lx %4s %*s %*s %lu %n", &start, &stop,
                        perms.data(), &inode, &used) < 4 ||
            inode != 0 || static_cast<std::size_t>(used) < line.size() ||
            std::string_view(perms.data()).substr(0, 3) != "rwx") {
            continue;
        }
        madvise(reinterpret_cast<void *>(start), stop - start, MADV_NOHUGEPAGE);
    }
}

template <class F> F function(const char *name) {
    return reinterpret_cast<F>(eglGetProcAddress(name));
}

// "/dev/dri/renderD128" and so on, or only the one that belongs to a device number.
std::vector<std::string> graphics_cards(dev_t wanted) {
    std::string folder = "/dev/dri";
    if (wanted != 0) {
        // The number may be that of the other file of the same card.
        folder = "/sys/dev/char/" + std::to_string(major(wanted)) + ":" +
                 std::to_string(minor(wanted)) + "/device/drm";
    }
    std::vector<std::string> cards;
    std::error_code ignored;
    for (std::filesystem::directory_iterator file(folder, ignored), end; file != end;
         file.increment(ignored)) {
        if (const std::string name = file->path().filename(); name.starts_with("renderD")) {
            cards.push_back("/dev/dri/" + name);
        }
    }
    std::ranges::sort(cards);
    return cards;
}

int duplicate(const Fd &file) {
    return fcntl(file.get(), F_DUPFD_CLOEXEC, 0);
}

Result<Dmabuf> copy_of(const Dmabuf &dmabuf) {
    Dmabuf copy{.width = dmabuf.width,
                .height = dmabuf.height,
                .format = dmabuf.format,
                .modifier = dmabuf.modifier,
                .plane_count = dmabuf.plane_count};
    for (std::size_t i = 0; i < static_cast<std::size_t>(copy.plane_count); i++) {
        const auto &plane = dmabuf.planes[i];
        copy.planes[i] = {Fd(duplicate(plane.fd)), plane.offset, plane.stride};
        if (!copy.planes[i].fd) {
            return system_failure("Could not share a picture with the compositor", errno);
        }
    }
    return copy;
}

} // namespace

// A picture in memory from GBM, or one that was opened again.
class GlDevice::Shared final : public GlPicture {
  public:
    Shared(GlDevice &device, int width, int height) noexcept : device_(device) {
        width_ = width;
        height_ = height;
        device_.objects_++;
    }
    Shared(const Shared &) = delete;
    Shared &operator=(const Shared &) = delete;
    ~Shared() override {
        texture_ = {};
        framebuffer_ = {};
        if (image_ != EGL_NO_IMAGE) {
            eglDestroyImage(device_.display_, image_);
        }
        if (memory_ != nullptr) {
            gbm_bo_destroy(memory_);
        }
        device_.objects_--;
    }

    Result<void> allocate(std::uint32_t format, std::span<const std::uint64_t> modifiers) {
        const auto width = static_cast<std::uint32_t>(width_);
        const auto height = static_cast<std::uint32_t>(height_);
        std::vector<std::uint64_t> exact(modifiers.begin(), modifiers.end());
        const bool any = std::erase(exact, any_modifier) > 0 || exact.empty();
        if (!exact.empty()) {
            memory_ = gbm_bo_create_with_modifiers2(
                device_.gbm_, width, height, format, exact.data(),
                static_cast<unsigned>(exact.size()), GBM_BO_USE_RENDERING);
        }
        if (memory_ == nullptr && any) {
            memory_ = gbm_bo_create(device_.gbm_, width, height, format, GBM_BO_USE_RENDERING);
        }
        if (memory_ == nullptr) {
            return system_failure("Could not get graphics memory for a picture of " +
                                      std::to_string(width_) + "x" + std::to_string(height_),
                                  errno);
        }
        return share().and_then([this](const Dmabuf &dmabuf) { return attach(dmabuf); });
    }

    Result<void> open(Dmabuf dmabuf) {
        opened_ = std::move(dmabuf);
        return attach(opened_);
    }

    // Lets OpenGL read and draw it.
    Result<void> attach(const Dmabuf &dmabuf) {
        static constexpr std::array<std::array<EGLAttrib, 5>, 4> names = {{
            {EGL_DMA_BUF_PLANE0_FD_EXT, EGL_DMA_BUF_PLANE0_OFFSET_EXT, EGL_DMA_BUF_PLANE0_PITCH_EXT,
             EGL_DMA_BUF_PLANE0_MODIFIER_LO_EXT, EGL_DMA_BUF_PLANE0_MODIFIER_HI_EXT},
            {EGL_DMA_BUF_PLANE1_FD_EXT, EGL_DMA_BUF_PLANE1_OFFSET_EXT, EGL_DMA_BUF_PLANE1_PITCH_EXT,
             EGL_DMA_BUF_PLANE1_MODIFIER_LO_EXT, EGL_DMA_BUF_PLANE1_MODIFIER_HI_EXT},
            {EGL_DMA_BUF_PLANE2_FD_EXT, EGL_DMA_BUF_PLANE2_OFFSET_EXT, EGL_DMA_BUF_PLANE2_PITCH_EXT,
             EGL_DMA_BUF_PLANE2_MODIFIER_LO_EXT, EGL_DMA_BUF_PLANE2_MODIFIER_HI_EXT},
            {EGL_DMA_BUF_PLANE3_FD_EXT, EGL_DMA_BUF_PLANE3_OFFSET_EXT, EGL_DMA_BUF_PLANE3_PITCH_EXT,
             EGL_DMA_BUF_PLANE3_MODIFIER_LO_EXT, EGL_DMA_BUF_PLANE3_MODIFIER_HI_EXT},
        }};
        std::vector<EGLAttrib> attributes = {
            EGL_WIDTH,    dmabuf.width, EGL_HEIGHT, dmabuf.height, EGL_LINUX_DRM_FOURCC_EXT,
            dmabuf.format};
        for (int i = 0; i < dmabuf.plane_count; i++) {
            const auto &plane = dmabuf.planes[static_cast<std::size_t>(i)];
            const auto &name = names[static_cast<std::size_t>(i)];
            attributes.insert(attributes.end(), {name[0], plane.fd.get(), name[1], plane.offset,
                                                 name[2], plane.stride});
            if (dmabuf.modifier != any_modifier) {
                attributes.insert(attributes.end(),
                                  {name[3], static_cast<EGLAttrib>(dmabuf.modifier & 0xffffffff),
                                   name[4], static_cast<EGLAttrib>(dmabuf.modifier >> 32)});
            }
        }
        attributes.push_back(EGL_NONE);
        image_ = eglCreateImage(device_.display_, EGL_NO_CONTEXT, EGL_LINUX_DMA_BUF_EXT, nullptr,
                                attributes.data());
        if (image_ == EGL_NO_IMAGE) {
            return failure("The graphics driver cannot use this picture (EGL error " +
                           std::to_string(eglGetError()) + ")");
        }
        texture_ = make_texture();
        device_.image_to_texture_(GL_TEXTURE_2D, image_);
        framebuffer_ = make_framebuffer(texture_);
        if (first_error() != GL_NO_ERROR ||
            glCheckFramebufferStatus(GL_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE) {
            return failure("The graphics driver cannot use this kind of picture");
        }
        return {};
    }

    Result<Dmabuf> share() const override {
        if (memory_ == nullptr) {
            return copy_of(opened_);
        }
        Dmabuf dmabuf{.width = width_,
                      .height = height_,
                      .format = gbm_bo_get_format(memory_),
                      .modifier = gbm_bo_get_modifier(memory_),
                      .plane_count = std::min(gbm_bo_get_plane_count(memory_), 4)};
        for (int i = 0; i < dmabuf.plane_count; i++) {
            auto &plane = dmabuf.planes[static_cast<std::size_t>(i)];
            plane.fd.reset(gbm_bo_get_fd_for_plane(memory_, i));
            plane.offset = gbm_bo_get_offset(memory_, i);
            plane.stride = gbm_bo_get_stride_for_plane(memory_, i);
            if (!plane.fd) {
                return system_failure("Could not share a picture with the compositor", errno);
            }
        }
        return dmabuf;
    }

    // Lets the compositor wait for the GPU, instead of us.
    void finish() override {
        EGLSync sync = EGL_NO_SYNC;
        if (device_.fence_to_fd_ != nullptr) {
            sync = eglCreateSync(device_.display_, EGL_SYNC_NATIVE_FENCE_ANDROID, nullptr);
        }
        glFlush();
        bool told = false;
        if (sync != EGL_NO_SYNC) {
            const Fd fence(device_.fence_to_fd_(device_.display_, sync));
            eglDestroySync(device_.display_, sync);
            const Fd memory(memory_ != nullptr ? gbm_bo_get_fd(memory_)
                                               : duplicate(opened_.planes[0].fd));
            dma_buf_import_sync_file with{.flags = DMA_BUF_SYNC_WRITE, .fd = fence.get()};
            told =
                fence && memory && ioctl(memory.get(), DMA_BUF_IOCTL_IMPORT_SYNC_FILE, &with) == 0;
        }
        if (!told) {
            glFinish();
        }
    }

  private:
    GlDevice &device_;
    gbm_bo *memory_ = nullptr;
    Dmabuf opened_; // instead of memory from GBM
    EGLImage image_ = EGL_NO_IMAGE;
};

class GlDevice::Counted final : public GlShader {
  public:
    explicit Counted(GlDevice &device) noexcept : device_(device) { device_.objects_++; }
    Counted(const Counted &) = delete;
    Counted &operator=(const Counted &) = delete;
    ~Counted() override { device_.objects_--; }

  private:
    GlDevice &device_;
};

Result<std::unique_ptr<Device>> GlDevice::open(const DeviceOptions &options) {
    if (options.software) {
        auto device = std::make_unique<GlDevice>(options);
        if (auto opened = device->open_software(); !opened) {
            return std::unexpected(std::move(opened.error()));
        }
        device->draw_once_without_huge_pages();
        return device;
    }
    const auto cards = graphics_cards(options.device);
    Error problem{"There is no graphics card with a driver for OpenGL"};
    for (const std::string &card : cards) {
        auto device = std::make_unique<GlDevice>(options);
        auto opened = device->open_graphics_card(card);
        if (opened) {
            return device;
        }
        problem = std::move(opened.error());
    }
    return std::unexpected(std::move(problem));
}

GlDevice::~GlDevice() {
    canvas_.shut_down();
    if (display_ != EGL_NO_DISPLAY) {
        eglMakeCurrent(display_, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
        if (context_ != EGL_NO_CONTEXT) {
            eglDestroyContext(display_, context_);
        }
        eglTerminate(display_);
        eglReleaseThread();
    }
    if (gbm_ != nullptr) {
        gbm_device_destroy(gbm_);
    }
}

Result<void> GlDevice::open_graphics_card(const std::string &path) {
    card_.reset(::open(path.c_str(), O_RDWR | O_CLOEXEC));
    if (!card_) {
        return system_failure("Could not open " + path, errno);
    }
    gbm_ = gbm_create_device(card_.get());
    if (gbm_ == nullptr) {
        return failure("There is no graphics driver for " + path);
    }
    display_ = eglGetPlatformDisplay(EGL_PLATFORM_GBM_KHR, gbm_, nullptr);
    if (auto started = start(); !started) {
        started.error().message += " on " + path;
        return started;
    }
    // Slower than drawing with Raster, and it needs far more memory.
    if (const std::string_view name = name_;
        name.starts_with("llvmpipe") || name.starts_with("softpipe")) {
        return failure("There is no graphics driver for " + path + ", only one that uses the CPU");
    }
    return {};
}

Result<void> GlDevice::open_software() {
    const auto query = function<PFNEGLQUERYDEVICESEXTPROC>("eglQueryDevicesEXT");
    const auto describe = function<PFNEGLQUERYDEVICESTRINGEXTPROC>("eglQueryDeviceStringEXT");
    std::array<EGLDeviceEXT, 32> devices{};
    EGLint count = 0;
    if (query != nullptr && describe != nullptr) {
        query(static_cast<EGLint>(devices.size()), devices.data(), &count);
    }
    for (int i = 0; i < count; i++) {
        const auto &device = devices[static_cast<std::size_t>(i)];
        const char *names = describe(device, EGL_EXTENSIONS);
        if (names != nullptr && contains(names, "EGL_MESA_device_software")) {
            display_ = eglGetPlatformDisplay(EGL_PLATFORM_DEVICE_EXT, device, nullptr);
            return start();
        }
    }
    return failure("There is no graphics driver that uses the CPU");
}

// llvmpipe maps 10 MiB for the code it generates the first time it draws, and leaves that
// behind when it is unloaded. With transparent huge pages, the few bytes it uses of it
// would take 2 MiB after every load. Huge pages stay off only while it draws here, since
// the programs that Minnow starts would inherit that.
void GlDevice::draw_once_without_huge_pages() noexcept {
    const int before = prctl(PR_GET_THP_DISABLE, 0, 0, 0, 0);
    if (before == 0 && prctl(PR_SET_THP_DISABLE, 1, 0, 0, 0) != 0) {
        return;
    }
    std::uint32_t pixel = 0;
    const paint::Area all{0, 0, 1, 1};
    if (canvas_.begin(paint::Pixels{&pixel, 1, 1, 1}, std::span(&all, 1))) {
        canvas_.box({0, 0, 1, 1}, {.top_left = 0.5F},
                    {.kind = paint::Fill::Kind::solid, .color = {255, 255, 255, 128}});
        (void)canvas_.end();
    }
    no_huge_pages_for_generated_code();
    if (before == 0) {
        prctl(PR_SET_THP_DISABLE, 0, 0, 0, 0);
    }
}

bool GlDevice::has(const char *extension) const {
    return contains(extensions_, extension);
}

Result<void> GlDevice::start() {
    if (display_ == EGL_NO_DISPLAY || eglInitialize(display_, nullptr, nullptr) == EGL_FALSE) {
        return failure("The graphics driver does not start");
    }
    extensions_ = eglQueryString(display_, EGL_EXTENSIONS);
    eglBindAPI(EGL_OPENGL_ES_API);
    std::vector<EGLint> attributes = {EGL_CONTEXT_MAJOR_VERSION, 3};
    // Without this, the driver may end the whole program when the GPU is reset.
    if (has("EGL_EXT_create_context_robustness")) {
        attributes.insert(attributes.end(), {EGL_CONTEXT_OPENGL_RESET_NOTIFICATION_STRATEGY_EXT,
                                             EGL_LOSE_CONTEXT_ON_RESET_EXT});
    }
    attributes.push_back(EGL_NONE);
    context_ = eglCreateContext(display_, EGL_NO_CONFIG_KHR, EGL_NO_CONTEXT, attributes.data());
    if (context_ == EGL_NO_CONTEXT ||
        eglMakeCurrent(display_, EGL_NO_SURFACE, EGL_NO_SURFACE, context_) == EGL_FALSE) {
        return failure("The graphics driver has no OpenGL ES 3");
    }
    name_ = reinterpret_cast<const char *>(glGetString(GL_RENDERER));
    const std::string_view names = reinterpret_cast<const char *>(glGetString(GL_EXTENSIONS));
    if (contains(names, "GL_KHR_robustness")) {
        reset_status = function<GLenum(GL_APIENTRY *)()>("glGetGraphicsResetStatusKHR");
    } else if (contains(names, "GL_EXT_robustness")) {
        reset_status = function<GLenum(GL_APIENTRY *)()>("glGetGraphicsResetStatusEXT");
    }
    if (has("EGL_EXT_image_dma_buf_import") && contains(names, "GL_OES_EGL_image")) {
        image_to_texture_ =
            function<PFNGLEGLIMAGETARGETTEXTURE2DOESPROC>("glEGLImageTargetTexture2DOES");
    }
    if (has("EGL_ANDROID_native_fence_sync")) {
        fence_to_fd_ = function<PFNEGLDUPNATIVEFENCEFDANDROIDPROC>("eglDupNativeFenceFDANDROID");
    }
    canvas_.device = this;
    canvas_.still_there = [](const void *device) noexcept {
        return !static_cast<const GlDevice *>(device)->lost();
    };
    return canvas_.prepare();
}

bool GlDevice::lost() const noexcept {
    lost_ = lost_ || (reset_status != nullptr && reset_status() != GL_NO_ERROR);
    return lost_;
}

Result<std::unique_ptr<Picture>> GlDevice::create(int width, int height, std::uint32_t format,
                                                  std::span<const std::uint64_t> modifiers) {
    if (width <= 0 || height <= 0) {
        return failure("A picture needs a size");
    }
    if (gbm_ == nullptr || image_to_texture_ == nullptr) {
        return failure("This graphics driver cannot share pictures with other programs");
    }
    canvas_.note_errors();
    auto picture = std::make_unique<Shared>(*this, width, height);
    auto allocated = picture->allocate(format, modifiers);
    canvas_.bind_target();
    if (!allocated) {
        return std::unexpected(std::move(allocated.error()));
    }
    return picture;
}

Result<std::unique_ptr<Picture>> GlDevice::open(Dmabuf dmabuf) {
    if (image_to_texture_ == nullptr) {
        return failure("This graphics driver cannot share pictures with other programs");
    }
    canvas_.note_errors();
    auto picture = std::make_unique<Shared>(*this, dmabuf.width, dmabuf.height);
    auto opened = picture->open(std::move(dmabuf));
    canvas_.bind_target();
    if (!opened) {
        return std::unexpected(std::move(opened.error()));
    }
    return picture;
}

Result<std::unique_ptr<Shader>> GlDevice::compile(std::string_view source, std::string_view name) {
    auto shader = std::make_unique<Counted>(*this);
    if (auto compiled = canvas_.compile(*shader, source, name); !compiled) {
        return std::unexpected(std::move(compiled.error()));
    }
    return shader;
}

} // namespace minnow::gpu
