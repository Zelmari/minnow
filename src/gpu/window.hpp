#pragma once

#include "base/error.hpp"
#include "base/signal.hpp"
#include "gpu/gpu.hpp"
#include "wayland/buffers.hpp"
#include "wayland/connection.hpp"

#include <chrono>
#include <cstdint>
#include <functional>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <vector>

struct wl_buffer;
struct zwp_linux_buffer_params_v1;
struct zwp_linux_dmabuf_feedback_v1;
struct zwp_linux_dmabuf_v1;

// Windows that draw with the GPU:
//
//     auto buffers = std::make_unique<WindowBuffers>(sharing, Reason{Feature::shader, place});
//     buffers_ = buffers.get();
//     window.set_buffers(std::move(buffers));
//     ...
//     void paint(const Frame &frame) override {
//         if (gpu::Canvas *canvas = buffers_->canvas()) {
//             draw(*canvas); // everything in frame.repaint, with shaders and blur
//         } else {
//             raster_.begin(...frame.pixels...); // the same without them
//         }
//     }
namespace minnow::gpu {

// How pictures get from the GPU to the compositor. One for the whole program.
class Sharing {
  public:
    // Asks the compositor which GPU it uses, so only create it when something needs
    // the GPU. Must be destroyed before the connection and after all windows.
    Sharing(wayland::Connection &connection, Gpu &gpu);
    ~Sharing();
    Sharing(const Sharing &) = delete;
    Sharing &operator=(const Sharing &) = delete;

    // The compositor has answered, or there is nothing to wait for.
    bool known() const noexcept { return known_; }
    Signal<> on_known;
    // How the pixels of a picture may be arranged. Empty if the compositor only
    // takes shared memory.
    std::span<const std::uint64_t> modifiers() const noexcept { return modifiers_; }

    // Offers a picture to the compositor. `done` runs later, with null if it does not
    // want the picture, and not at all if nobody holds `asking` any more.
    using Done = std::function<void(wayland::Owned<wl_buffer>)>;
    Result<void> offer(const Picture &picture, std::weak_ptr<void> asking, Done done);

    // Tells Connection::on_problem why something is left out. If several windows have
    // the same problem, only the first one says so.
    void report(const Reason &reason, const std::string &problem, const char *effect = nullptr);
    // A window has to do without the GPU, so others probably have to as well. This can
    // come in the middle of a frame.
    Signal<const Error &> on_given_up;
    // The config has changed, so everything may be tried again.
    void start_over();
    // How long windows keep what they need for the next frame.
    Loop::Duration rest_after = std::chrono::seconds(5);

    wayland::Connection &connection() const noexcept { return connection_; }
    Gpu &gpu() const noexcept { return gpu_; }

  private:
    struct Events;
    struct Offer {
        Sharing *sharing; // null after its end
        wayland::Owned<zwp_linux_buffer_params_v1> object;
        std::weak_ptr<void> asking;
        Done done;
    };

    wayland::Connection &connection_;
    Gpu &gpu_;
    wayland::Owned<zwp_linux_dmabuf_v1> manager_;
    wayland::Owned<zwp_linux_dmabuf_feedback_v1> feedback_;
    std::vector<std::shared_ptr<Offer>> offers_;
    // Entries of the compositor's table that are of use to us.
    struct Entry {
        std::uint16_t index;
        std::uint64_t modifier;
    };
    std::vector<Entry> table_;
    std::vector<std::uint64_t> modifiers_, next_;
    std::vector<std::string> reported_;
    bool known_ = false;
};

// The buffers of one window. The driver is loaded for the first frame. If that
// fails, or the driver cannot go on, the window is drawn on the CPU until it is
// hidden, and Connection::on_problem says why. After a reset of the GPU, everything
// is painted again.
//
// When the window has been quiet for some seconds, only the compositor still has
// its picture. The driver can then be unloaded, although the window is visible.
class WindowBuffers final : public wayland::Buffers {
  public:
    WindowBuffers(Sharing &sharing, Reason reason);
    ~WindowBuffers() override;

    // To paint the current frame with. Null outside of paint(), and if the frame has
    // to be painted on the CPU.
    Canvas *canvas() const noexcept { return canvas_; }
    // Compiles a shader, or finds it again if a frame before has used it. Only
    // for paint(), and only valid until its end.
    Result<const Shader *> shader(std::string_view source, std::string_view name);

    bool ready(wayland::Size size) override;
    Result<void> begin(wayland::Frame &frame) override;
    void commit(wl_surface *surface, const wayland::Damage &damage) override;
    bool has_spare() const noexcept override;
    Loop::Duration quiet_time() const noexcept override { return sharing_.rest_after; }
    void trim() noexcept override;
    void clear() noexcept override;

  private:
    enum class Mode : std::uint8_t {
        shared, // the compositor uses the memory of the GPU
        copied, // the GPU draws, but the compositor gets a copy in shared memory
        cpu,
        lost, // waits for Gpu::on_lost
    };
    struct Buffer {
        WindowBuffers &owner;
        std::unique_ptr<Picture> picture;
        wayland::Owned<wl_buffer> object; // null until the compositor has agreed
        bool busy = false;                // the compositor may be reading it
        wayland::Damage outdated;         // differs from what is shown
        bool usable() const noexcept { return object != nullptr && !busy; }
    };
    struct Compiled {
        std::string source, name;
        Result<std::unique_ptr<Shader>> shader; // or the mistake
        bool used = true;                       // in this frame
    };

    bool prepare(wayland::Size size);
    Result<void> add(wayland::Size size);
    void agreed(Buffer &buffer, wayland::Owned<wl_buffer> object);
    static void released(Buffer &buffer);
    Result<void> begin_shared(wayland::Frame &frame);
    void commit_shared(wl_surface *surface, const wayland::Damage &changed);
    void commit_nothing(wl_surface *surface);
    void go_on_without(const Error &problem);
    void use_copies(const Error &problem);
    // Frees everything that needs the driver. The compositor keeps the picture.
    void let_go() noexcept;
    void drop_pictures() noexcept;
    void tell_available() const;

    Sharing &sharing_;
    Reason reason_;
    Gpu::Use use_; // destroyed after everything from its device
    Mode mode_ = Mode::shared;
    bool showing_ = false; // the window is visible
    bool by_gpu_ = false;  // who drew what it shows
    std::unique_ptr<wayland::Buffers> memory_;
    std::vector<std::shared_ptr<Buffer>> buffers_;
    // On the screen until the next commit, but of no other use.
    std::vector<std::shared_ptr<Buffer>> replaced_;
    Buffer *shown_ = nullptr; // the last one committed
    Buffer *next_ = nullptr;  // being painted
    wayland::Size size_;
    std::vector<Compiled> shaders_;
    Canvas *canvas_ = nullptr;
    wayland::Size drawing_; // of the current frame
    Signal<const Error &>::Listener on_lost_;
    Signal<>::Listener on_known_;
};

} // namespace minnow::gpu
