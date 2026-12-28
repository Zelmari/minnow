#pragma once

#include "base/error.hpp"
#include "image/fit.hpp"

#include <cstddef>
#include <cstdint>
#include <functional>
#include <span>
#include <utility>

// Blocks of pixels: premultiplied ARGB, 32 bits each, no gaps between rows.
namespace minnow::image {

class Pixels {
  public:
    Pixels() noexcept = default;
    Pixels(Pixels &&other) noexcept
        : data_(std::exchange(other.data_, nullptr)), width_(other.width_), height_(other.height_),
          mapped_(other.mapped_) {}
    Pixels &operator=(Pixels &&other) noexcept {
        std::swap(data_, other.data_);
        std::swap(width_, other.width_);
        std::swap(height_, other.height_);
        std::swap(mapped_, other.mapped_);
        return *this;
    }
    ~Pixels();

    // Transparent pixels.
    static Result<Pixels> create(int width, int height);
    // Takes over what a memory file holds. The file must have exactly the right
    // size, and seals that keep its owner from changing it. Small pictures are
    // copied, because a mapping takes at least one page.
    static Result<Pixels> from_memory_file(int fd, int width, int height);

    explicit operator bool() const noexcept { return data_ != nullptr; }
    int width() const noexcept { return width_; }
    int height() const noexcept { return height_; }
    std::size_t size() const noexcept {
        return static_cast<std::size_t>(width_) * static_cast<std::size_t>(height_);
    }
    std::size_t bytes() const noexcept { return size() * sizeof(std::uint32_t); }
    // Pixels from a memory file must not be written to.
    std::uint32_t *data() noexcept { return data_; }
    const std::uint32_t *data() const noexcept { return data_; }
    std::span<const std::byte> as_bytes() const noexcept {
        return std::as_bytes(std::span(data_, size()));
    }

  private:
    Pixels(std::uint32_t *data, int width, int height, bool mapped) noexcept
        : data_(data), width_(width), height_(height), mapped_(mapped) {}
    std::uint32_t *data_ = nullptr;
    int width_ = 0, height_ = 0;
    bool mapped_ = false;
};

// Whether a result may have this size, see limits::image_side and image_bytes.
bool size_allowed(std::int64_t width, std::int64_t height) noexcept;

inline std::uint32_t premultiply(std::uint32_t red, std::uint32_t green, std::uint32_t blue,
                                 std::uint32_t alpha) noexcept {
    const auto scale = [alpha](std::uint32_t value) { return (value * alpha + 127) / 255; };
    return alpha << 24 | scale(red) << 16 | scale(green) << 8 | scale(blue);
}

// Resizes and cuts to the target. The natural size is the one to go by if the
// source was already shrunk while decoding.
Result<Pixels> fit(Pixels source, int natural_width, int natural_height, const Target &target);

// The same for a source that is made on the way: returns row `y`, which has to stay
// until the next call. Rows come in order, each at most once.
using Rows = std::function<const std::uint32_t *(int y)>;
Result<Pixels> fit(const Rows &source, int source_width, int source_height, int natural_width,
                   int natural_height, const Target &target);

} // namespace minnow::image
