#pragma once

#include "base/loop.hpp"
#include "ui/tree.hpp"
#include "wayland/capture.hpp"
#include "wayland/connection.hpp"

#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace minnow::shell {

// Still pictures of the windows of other programs, for elements that show one. The
// CPU does everything. A picture is taken when an element asks for it, made as small
// as it is shown, and freed when no element needs it any more. The small pictures and
// the whole windows that are being taken share the memory limit of the settings, but
// one window may always be taken.
class WindowPictures {
  public:
    // changed: an element has another picture, or can have none.
    WindowPictures(wayland::Connection &connection, std::function<void(ui::Handle)> changed,
                   std::function<void(const std::string &)> problem);
    ~WindowPictures();
    WindowPictures(const WindowPictures &) = delete;
    WindowPictures &operator=(const WindowPictures &) = delete;

    // The source without its prefix. Must be destroyed before this.
    std::unique_ptr<ui::Picture> request(std::string_view identifier,
                                         const ui::Pictures::Request &request, ui::Handle element);
    // Takes another picture of a window if somebody shows it.
    void take_again(std::string_view identifier);

    // The bytes of all small pictures.
    std::size_t bytes() const noexcept { return bytes_; }

  private:
    struct List;
    struct Small;
    struct Window;
    class Shown;

    Window *find(std::string_view identifier) const noexcept;
    void forget(Shown &shown) noexcept;
    void go_on();
    bool start(Window &window);
    bool fits(const Window &window, std::size_t bytes) const noexcept;
    bool allow(Window &window, std::size_t bytes);
    void finish(Window &window, const wayland::Capture::Image &image);
    void give_up(Window &window, std::string_view why = {});
    void done(Window &window);
    void tell(const std::vector<ui::Handle> &elements);
    void plan(Loop::Clock::time_point reached = {});
    void stop_list();

    wayland::Connection &connection_;
    std::function<void(ui::Handle)> changed_;
    std::function<void(const std::string &)> problem_;
    WindowPictureSettings settings_{};
    std::size_t bytes_ = 0, freed_ = 0;
    std::size_t in_flight_ = 0; // whole windows that are being taken
    std::uint64_t last_id_ = 0;
    bool reported_ = false;      // that the memory is used up
    std::shared_ptr<List> list_; // while somebody shows a window
    std::vector<std::unique_ptr<Window>> windows_;
    Loop::Timer soon_;  // the next ones get their turn
    Loop::Timer again_; // for refresh_every
    Loop::Clock::time_point planned_{};
    Loop::Timer tidy_;
};

} // namespace minnow::shell
