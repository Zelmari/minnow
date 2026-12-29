#pragma once

#include "base/loop.hpp"
#include "gpu/gpu.hpp"
#include "gpu/window.hpp"
#include "wayland/connection.hpp"

#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <vector>

struct ext_foreign_toplevel_handle_v1;
struct ext_image_capture_source_v1;
struct ext_image_copy_capture_frame_v1;
struct ext_image_copy_capture_session_v1;

namespace minnow::gpu {

// What another window shows, while it changes. The compositor writes into pictures
// of ours, so the pixels never leave the graphics memory:
//
//     LiveWindow preview(sharing, desktop_window.identifier, reason,
//                        [&] { damage(preview_area); window.request_frame(); });
//     ...
//     if (const Picture *picture = preview.picture()) { // in paint()
//         canvas->picture(*picture, rect, corners, 1);
//     }
class LiveWindow {
  public:
    // `identifier` is the name of the window in ext_foreign_toplevel_list_v1. `changed`
    // runs when there is a new picture, or when there will be none any more.
    LiveWindow(Sharing &sharing, std::string identifier, Reason reason,
               std::function<void()> changed);
    ~LiveWindow();
    LiveWindow(const LiveWindow &) = delete;
    LiveWindow &operator=(const LiveWindow &) = delete;

    // The newest picture, or null if there is none. This also asks for the next one, so
    // that the compositor copies nothing that is not looked at. It costs nothing while
    // the other window stays the same. A few seconds after the last call, only the pixels
    // are kept, so that the driver can be unloaded.
    const Picture *picture();
    // The other window is gone, or cannot be shown. There will be no picture any more.
    bool over() const noexcept { return state_ == State::over; }

  private:
    struct Events;
    struct Search;
    enum class State : std::uint8_t { idle, searching, running, over };
    struct Wanted {
        int width = 0, height = 0;
        std::uint32_t format = 0;
        std::vector<std::uint64_t> modifiers{};
        bool operator==(const Wanted &) const = default;
    };
    struct Buffer {
        std::unique_ptr<Picture> picture; // null while it rests
        Dmabuf resting;                   // to open it again
        wayland::Owned<wl_buffer> object; // null until the compositor has agreed
        int kind;                         // of what was wanted
    };

    void search();
    void stop_search();
    void found(ext_foreign_toplevel_handle_v1 *toplevel);
    void start_session();
    void capture();
    void add(Device &device);
    template <class Which> void drop_buffers(const Which &which);
    void rest();
    bool open(Buffer &buffer);
    // After the pixels are lost. Only the first picture of a session comes at once.
    void start_again();
    void end(const char *problem);

    Sharing &sharing_;
    std::string identifier_;
    Reason reason_;
    Loop::Timer changed_; // tells the owner from the loop
    Loop::Timer quiet_;   // nobody has looked for a while
    Gpu::Use use_;        // destroyed after everything from its device
    State state_ = State::idle;
    bool asked_ = false;   // for a new picture
    bool resting_ = false; // until somebody looks

    std::shared_ptr<Search> search_;
    wayland::Owned<ext_image_capture_source_v1> source_;
    wayland::Owned<ext_image_copy_capture_session_v1> session_;
    wayland::Owned<ext_image_copy_capture_frame_v1> frame_;

    Wanted next_, wanted_;
    int kind_ = 0;         // counts up when something else is wanted
    bool known_ = false;   // what is wanted
    bool renewed_ = false; // since the last capture began
    std::vector<std::shared_ptr<Buffer>> buffers_;
    Buffer *newest_ = nullptr, *filling_ = nullptr;
    Signal<const Error &>::Listener on_lost_;
};

} // namespace minnow::gpu
