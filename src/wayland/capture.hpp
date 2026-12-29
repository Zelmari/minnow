#pragma once

#include "wayland/connection.hpp"
#include "wayland/geometry.hpp"

#include <cerrno>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>

struct ext_foreign_toplevel_handle_v1;

namespace minnow::wayland {

// Takes one picture of a window, also of one that is hidden behind others.
// Destroy it when the picture is there, or to stop waiting: the compositor may
// never answer.
class Capture {
  public:
    struct Image {
        // Premultiplied 0xaarrggbb, row by row. Valid only during the call.
        const std::uint32_t *pixels = nullptr;
        Size size;
        // The alpha channel holds nothing useful.
        bool opaque = false;
        // Red and blue change places: 0xaabbggrr.
        bool swapped = false;
        // How the picture was turned, as in wl_output::transform.
        std::uint32_t transform = 0;
    };
    // Called at most once, never before window() returns. It may destroy the capture.
    using Done = std::function<void(Result<Image>)>;
    // Asked with the bytes of the whole window before they are taken. If it says no,
    // the capture waits for go_on(). It may not destroy the capture.
    using Allow = std::function<bool(std::size_t bytes)>;

    // The code of the error when the window is gone, which is no fault.
    static constexpr int gone = ESRCH;

    static bool supported(const Connection &connection) noexcept;
    static Result<std::unique_ptr<Capture>> window(Connection &connection,
                                                   ext_foreign_toplevel_handle_v1 *toplevel,
                                                   Done done, Allow allow = {});
    // Asks again after a no.
    void go_on();
    // The bytes it waits for after a no, or 0.
    std::size_t waiting() const noexcept;
    ~Capture();
    Capture(const Capture &) = delete;
    Capture &operator=(const Capture &) = delete;

  private:
    struct State;
    explicit Capture(std::unique_ptr<State> state) noexcept;
    std::unique_ptr<State> state_;
};

} // namespace minnow::wayland
