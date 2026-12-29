#pragma once

#include "image/cache.hpp"
#include "shell/window_pictures.hpp"
#include "ui/tree.hpp"

#include <functional>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

namespace minnow::shell {

// Gets the icons and pictures of elements from the image cache.
class Pictures final : public ui::Pictures {
  public:
    // problem: told once about each icon or picture that cannot be shown.
    Pictures(Loop &loop, image::CacheOptions options,
             std::function<void(const std::string &)> problem);

    std::unique_ptr<ui::Picture> request(const Request &request, ui::Handle element) override;

    // Whom to tell when a picture has arrived. Needed before the first request.
    void set_elements(ui::Context &elements) noexcept { elements_ = &elements; }
    // Where to look for pictures whose path does not begin with a slash or "~/".
    void set_folder(std::string folder) { folder_ = std::move(folder); }
    // Where to get still pictures of windows. Without it, there are none. The connection
    // must outlive this.
    void set_connection(wayland::Connection &connection);
    // Takes another picture of this window for everybody who shows one.
    void take_window(std::string_view identifier);
    // Null as long as nobody has asked for one.
    const WindowPictures *windows() const noexcept { return windows_.get(); }
    image::Cache &cache() noexcept { return cache_; }
    // Whether some of them are still on their way.
    bool loading() const noexcept;

  private:
    class Shown;
    // Loads the first of these names, or one of the next if that is not there. Only
    // names counts, and not the source of the request.
    void load(Shown &shown, const Request &request, std::string_view names, ui::Handle element);
    void ask(Shown &shown, const Request &request, std::string_view name,
             std::function<void()> changed);
    void complain(std::string_view source, const Shown &shown, bool icon);

    image::Cache cache_;
    std::function<void(const std::string &)> problem_;
    ui::Context *elements_ = nullptr;
    wayland::Connection *connection_ = nullptr;
    std::unique_ptr<WindowPictures> windows_;
    std::vector<const Shown *> shown_;
    std::string folder_;
    std::vector<std::size_t> reported_; // hashes of sources
};

// The icon theme that the user has chosen for other apps. Without one, Adwaita, which
// most apps bring along and which has the usual symbolic icons.
std::string icon_theme();

} // namespace minnow::shell
