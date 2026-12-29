#pragma once

#include "base/error.hpp"
#include "base/fd.hpp"
#include "paint/canvas.hpp"
#include "paint/raster.hpp"

#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <sys/types.h>
#include <variant>
#include <vector>

// What the GPU module offers. This is all that the rest of Minnow sees of it:
// nothing here needs EGL, OpenGL or GBM. See gpu.hpp for how to get a Device.
namespace minnow::gpu {

// A picture in graphics memory that other programs can use as well.
struct Dmabuf {
    struct Plane {
        Fd fd;
        std::uint32_t offset = 0, stride = 0; // bytes
    };
    int width = 0, height = 0;
    std::uint32_t format = 0;   // a DRM format such as argb8888
    std::uint64_t modifier = 0; // how the pixels are arranged
    std::array<Plane, 4> planes{};
    int plane_count = 0;
};

inline constexpr std::uint32_t argb8888 = 0x34325241, xrgb8888 = 0x34325258;
// The driver decides, and tells other programs in its own way.
inline constexpr std::uint64_t any_modifier = 0x00ffffffffffffff;

// Pixels in graphics memory that the compositor can use as well: what a window
// shows, or where the compositor puts what another window shows.
class Picture {
  public:
    virtual ~Picture() = default;
    virtual int width() const noexcept = 0;
    virtual int height() const noexcept = 0;
    virtual Result<Dmabuf> share() const = 0;
};

// A value for a shader: a number, or a color.
struct Input {
    std::string_view name;
    std::variant<float, paint::Color> value;
};

// A shader from a config. It is a piece of GLSL ES 3.00 with this function:
//
//     uniform float strength;   // inputs
//     uniform vec4 tint;
//     vec4 color(vec2 position) {
//         return mix(vec4(0, 0, 0, 1), tint, strength * position.x / size.x);
//     }
//
// position and size are in real pixels, from the top left corner. Colors are red,
// green, blue and alpha from 0 to 1, not premultiplied. A shader that never ends
// makes the driver reset the GPU, which other programs feel as well.
class Shader {
  public:
    struct Declared {
        std::string name;
        bool color; // or a number
        bool operator==(const Declared &) const = default;
    };
    virtual ~Shader() = default;
    // The inputs that make a difference, in no particular order.
    virtual std::span<const Declared> inputs() const noexcept = 0;
};

using paint::blur_reach, paint::most_blur;

// Draws with the GPU, and can do more than other canvases. Everything between
// begin() and end() goes into one picture.
class Canvas : public paint::Canvas {
  public:
    // Starts a frame that changes nothing outside of the damaged areas.
    virtual Result<void> begin(Picture &target, std::span<const paint::Area> damage) = 0;
    // The same for a picture in ordinary memory. It is slower, because the result
    // has to be copied back.
    virtual Result<void> begin(const paint::Pixels &target,
                               std::span<const paint::Area> damage) = 0;
    // If this fails, the picture is worthless, and usually the GPU is lost.
    virtual Result<void> end() = 0;
    // Gives the frame up. Until the next begin(), drawing does nothing.
    virtual void cancel() noexcept = 0;

    // Copies these areas from a picture of this device with the size of the target.
    virtual void copy(const Picture &from, std::span<const paint::Area> areas) = 0;

    // Fills a rounded box. Inputs without a value are 0, unknown ones are ignored.
    virtual void shader(const paint::Rect &rect, const paint::Corners &corners,
                        const Shader &shader, std::span<const Input> inputs, float opacity) = 0;
    // Blurs what has been drawn in this rounded box so far. The deviation is what
    // CSS calls the radius in blur(). The result depends on blur_reach() pixels
    // around the box, so either all of that is damaged or nothing in it.
    virtual void blur(const paint::Rect &rect, const paint::Corners &corners, float deviation) = 0;
    // Scaled to fill rect, for example to show another window.
    virtual void picture(const Picture &picture, const paint::Rect &rect,
                         const paint::Corners &corners, float opacity) = 0;
};

// One GPU. Everything that comes from it must be destroyed before it.
class Device {
  public:
    virtual ~Device() = default;
    // As the driver calls it.
    virtual const std::string &name() const noexcept = 0;
    // The driver has reset the GPU or it was unplugged. Everything from this device
    // is worthless from then on, but still safe to use and to destroy.
    virtual bool lost() const noexcept = 0;

    virtual Canvas &canvas() noexcept = 0;
    // Pictures and shaders can also be made in the middle of a frame.
    //
    // A picture with one of these modifiers. Its pixels can be anything at first.
    virtual Result<std::unique_ptr<Picture>> create(int width, int height, std::uint32_t format,
                                                    std::span<const std::uint64_t> modifiers) = 0;
    // The same picture as one that was shared, also if its device is gone by now.
    virtual Result<std::unique_ptr<Picture>> open(Dmabuf dmabuf) = 0;
    // The name appears in messages about mistakes: "wave.glsl:3: ...".
    virtual Result<std::unique_ptr<Shader>> compile(std::string_view source,
                                                    std::string_view name) = 0;

    // Graphics memory for glyphs, images and groups. Pictures are not included.
    virtual std::size_t memory() const noexcept = 0;
    // Frees that memory and gives up the current frame. It comes back when it is needed.
    virtual void trim() noexcept = 0;
    // Pictures and shaders that have not been destroyed yet.
    virtual int objects() const noexcept = 0;
};

struct DeviceOptions {
    // The GPU of the compositor, or 0 for the first one that works.
    dev_t device = 0;
    // Draw on the CPU with the driver's own software renderer. For tests.
    bool software = false;
    // The most graphics memory for glyphs and images, in bytes.
    std::size_t texture_limit = std::size_t{64} << 20;
    // The most words and signs of a shader, once its macros are expanded. Everything
    // waits while the driver compiles them.
    double shader_size = 20'000;
};

// What the module gives to the program that loads it.
struct Module {
    // Must be the same as module_version of the program.
    std::string_view version;
    Result<std::unique_ptr<Device>> (*open)(const DeviceOptions &options) noexcept;
};
inline constexpr std::string_view module_version = MINNOW_VERSION;
inline constexpr const char *module_symbol = "minnow_gpu_module";
using ModuleFunction = const Module *();

} // namespace minnow::gpu
