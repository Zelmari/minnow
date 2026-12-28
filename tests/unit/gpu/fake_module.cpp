// Takes the place of the GPU module in tests, so that no driver is needed and
// everything can go wrong. It draws with Raster.
#include "fake_module.hpp"
#include "gpu/device.hpp"

#include <algorithm>
#include <cstdlib>
#include <sys/mman.h>
#include <unistd.h>
#include <utility>

namespace {

using namespace minnow;
using namespace minnow::gpu;
using namespace minnow::paint;

FakeModule fake{};

class FakePicture final : public Picture {
  public:
    FakePicture(int width, int height, std::uint32_t format)
        : FakePicture(width, height, format, Fd(memfd_create("fake-picture", MFD_CLOEXEC))) {
        std::fill_n(pixels_, bytes() / 4, 0xffff00ff); // nobody has drawn this
    }
    FakePicture(int width, int height, std::uint32_t format, Fd file)
        : width_(width), height_(height), format_(format), file_(std::move(file)) {
        void *memory =
            ftruncate(file_.get(), static_cast<off_t>(bytes())) == 0
                ? mmap(nullptr, bytes(), PROT_READ | PROT_WRITE, MAP_SHARED, file_.get(), 0)
                : MAP_FAILED;
        if (memory == MAP_FAILED) {
            std::abort();
        }
        pixels_ = static_cast<std::uint32_t *>(memory);
        fake.pictures++;
    }
    FakePicture(const FakePicture &) = delete;
    FakePicture &operator=(const FakePicture &) = delete;
    ~FakePicture() override {
        munmap(pixels_, bytes());
        fake.pictures--;
    }
    int width() const noexcept override { return width_; }
    int height() const noexcept override { return height_; }
    Result<Dmabuf> share() const override {
        Dmabuf dmabuf{
            .width = width_, .height = height_, .format = format_, .modifier = 0, .plane_count = 1};
        dmabuf.planes[0].fd.reset(dup(file_.get()));
        dmabuf.planes[0].stride = static_cast<std::uint32_t>(stride()) * 4;
        return dmabuf;
    }
    Pixels view() const { return {pixels_, width_, height_, stride()}; }

  private:
    int stride() const { return width_ + fake_gap; }
    std::size_t bytes() const {
        return static_cast<std::size_t>(stride()) * static_cast<std::size_t>(height_) * 4;
    }
    int width_, height_;
    std::uint32_t format_;
    Fd file_;
    std::uint32_t *pixels_ = nullptr;
};

class FakeShader final : public Shader {
  public:
    FakeShader() noexcept { fake.shaders++; }
    FakeShader(const FakeShader &) = delete;
    FakeShader &operator=(const FakeShader &) = delete;
    ~FakeShader() override { fake.shaders--; }
    std::span<const Declared> inputs() const noexcept override { return {}; }
};

class FakeCanvas final : public gpu::Canvas {
  public:
    Result<void> begin(const Pixels &target, std::span<const Area> damage) override {
        if (std::exchange(fake.cannot_draw, false)) {
            return failure("There is not enough graphics memory");
        }
        target_ = target;
        raster_.begin(target, damage);
        return {};
    }
    Result<void> begin(Picture &target, std::span<const Area> damage) override {
        return begin(static_cast<FakePicture &>(target).view(), damage);
    }
    Result<void> end() override {
        raster_.end();
        return fake.lost ? failure("The graphics driver has reset the GPU")
               : std::exchange(fake.no_memory, false)
                   ? failure("There is not enough graphics memory")
                   : Result<void>();
    }
    void cancel() noexcept override { raster_.end(); }
    void copy(const Picture &from, std::span<const Area> areas) override {
        const Pixels source = static_cast<const FakePicture &>(from).view();
        for (const Area &area : areas) {
            for (int y = area.y; y < area.y + area.height; y++) {
                std::copy_n(source.data + std::ptrdiff_t{y} * source.stride + area.x, area.width,
                            target_.data + std::ptrdiff_t{y} * target_.stride + area.x);
            }
        }
    }
    void shader(const Rect &rect, const Corners &corners, const Shader &, std::span<const Input>,
                float) override {
        raster_.box(rect, corners, {.kind = Fill::Kind::solid, .color = {255, 255, 0}});
    }
    void blur(const Rect &, const Corners &, float) override {}
    void picture(const Picture &picture, const Rect &rect, const Corners &corners,
                 float opacity) override {
        const Pixels from = static_cast<const FakePicture &>(picture).view();
        raster_.image({from.data, from.width, from.height, from.stride}, rect, corners, opacity,
                      nullptr);
    }

    void push_clip(const Rect &rect, const Corners &corners) override {
        raster_.push_clip(rect, corners);
    }
    void push_opacity(const Rect &bounds, float opacity) override {
        raster_.push_opacity(bounds, opacity);
    }
    void pop() override { raster_.pop(); }
    Area visible() const override { return raster_.visible(); }
    void clear(const Area &area, Color color) override { raster_.clear(area, color); }
    void box(const Rect &rect, const Corners &corners, const Fill &fill) override {
        raster_.box(rect, corners, fill);
    }
    void border(const Rect &rect, const Corners &corners, const Border &border) override {
        raster_.border(rect, corners, border);
    }
    void shadow(const Rect &rect, const Corners &corners, const Shadow &shadow) override {
        raster_.shadow(rect, corners, shadow);
    }
    void glyphs(std::span<const PlacedGlyph> glyphs, Color color) override {
        raster_.glyphs(glyphs, color);
    }
    void image(const Image &image, const Rect &rect, const Corners &corners, float opacity,
               const Color *tint) override {
        raster_.image(image, rect, corners, opacity, tint);
    }
    void line(std::span<const Point> points, float width, Color color) override {
        raster_.line(points, width, color);
    }
    void area_below(std::span<const Point> points, float base, const Fill &fill) override {
        raster_.area_below(points, base, fill);
    }
    void arc(Point center, float radius, float width, float from, float sweep, bool round_ends,
             Color color) override {
        raster_.arc(center, radius, width, from, sweep, round_ends, color);
    }

  private:
    Raster raster_;
    Pixels target_;
};

class FakeDevice final : public Device {
  public:
    explicit FakeDevice(bool software) noexcept : software_(software) { fake.devices++; }
    FakeDevice(const FakeDevice &) = delete;
    FakeDevice &operator=(const FakeDevice &) = delete;
    ~FakeDevice() override { fake.devices--; }
    const std::string &name() const noexcept override { return name_; }
    bool lost() const noexcept override { return fake.lost; }
    gpu::Canvas &canvas() noexcept override { return canvas_; }
    Result<std::unique_ptr<Picture>> create(int width, int height, std::uint32_t format,
                                            std::span<const std::uint64_t> modifiers) override {
        if (software_ || !std::ranges::contains(modifiers, std::uint64_t{0})) {
            return failure("This graphics driver cannot share pictures with other programs");
        }
        return std::make_unique<FakePicture>(width, height, format);
    }
    Result<std::unique_ptr<Picture>> open(Dmabuf dmabuf) override {
        if (std::exchange(fake.cannot_open, false)) {
            return failure("The graphics driver cannot use this picture");
        }
        return std::make_unique<FakePicture>(dmabuf.width, dmabuf.height, dmabuf.format,
                                             std::move(dmabuf.planes[0].fd));
    }
    Result<std::unique_ptr<Shader>> compile(std::string_view source,
                                            std::string_view name) override {
        fake.compiled++;
        if (source != fake_shader) {
            return failure(std::string(name) + ":1: this is not a color");
        }
        return std::make_unique<FakeShader>();
    }
    std::size_t memory() const noexcept override { return 0; }
    void trim() noexcept override {}
    int objects() const noexcept override { return fake.pictures + fake.shaders; }

  private:
    bool software_;
    std::string name_ = "fake";
    FakeCanvas canvas_;
};

Result<std::unique_ptr<Device>> open(const DeviceOptions &options) noexcept {
    if (options.texture_limit == 0) {
        return failure("There is no graphics card");
    }
    fake = {};
    fake.card = options.device;
    return std::make_unique<FakeDevice>(options.software);
}

} // namespace

extern "C" [[gnu::visibility("default")]] FakeModule *fake_module() {
    return &fake;
}

extern "C" [[gnu::visibility("default")]] const Module *minnow_gpu_module() {
    static constexpr Module module{FAKE_VERSION, open};
    return &module;
}
