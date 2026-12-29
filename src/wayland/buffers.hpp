#pragma once

#include "base/error.hpp"
#include "wayland/geometry.hpp"

#include <chrono>
#include <cstdint>
#include <functional>
#include <memory>

struct wl_surface;

namespace minnow::wayland {

class Connection;

// A picture to paint, in real pixels.
struct Frame {
    Size size{};
    // Premultiplied ARGB. Null if the pixels are not in memory, because the
    // window draws with the GPU.
    std::uint32_t *pixels = nullptr;
    int stride = 0; // pixels from one row to the next
    // Everything in here must be painted, starting with a clear. The rest is
    // already right and must not be touched.
    Damage repaint{};
};

// Where the pixels of one window live. The window decides when to draw, this
// decides into what. Shared memory is the default, and another kind can be put
// in its place with Window::set_buffers().
class Buffers {
  public:
    virtual ~Buffers() = default;

    // Whether begin() would find a buffer of this size that the compositor does
    // not use. After false, available() is called when that changes.
    virtual bool ready(Size size) = 0;
    // Starts a frame. frame.size and frame.repaint are filled in with the wanted
    // size and what changed since the last frame. This adds the pixels, and more
    // to repaint if the buffer holds an older picture.
    virtual Result<void> begin(Frame &frame) = 0;
    // Shows the painted frame: attaches it, reports the changed area and commits
    // the surface.
    virtual void commit(wl_surface *surface, const Damage &changed) = 0;

    // Whether trim() would free something.
    virtual bool has_spare() const noexcept = 0;
    // Frees what a window that rarely changes does not need.
    virtual void trim() noexcept = 0;
    // Frees everything. The window is hidden.
    virtual void clear() noexcept = 0;

    // How long a window waits after the last change before it calls trim(). It may
    // take twice as long, to share a wakeup.
    virtual std::chrono::steady_clock::duration quiet_time() const noexcept {
        return std::chrono::seconds(5);
    }

    // Set by the window. Call it whenever the compositor gives a buffer back.
    std::function<void()> available;
    // Set by the window. Call it when the last picture is worthless, for example
    // because the GPU was reset. The next frame follows soon and paints everything.
    std::function<void()> lost;
};

// Pixels in memory shared with the compositor. There are two buffers while the
// window is changing, and one when it is quiet or if the compositor gives
// buffers back at once.
std::unique_ptr<Buffers> shared_memory_buffers(Connection &connection);

} // namespace minnow::wayland
