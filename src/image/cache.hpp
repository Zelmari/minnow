#pragma once

#include "base/limits.hpp"
#include "base/loop.hpp"
#include "image/fit.hpp"
#include "image/raw.hpp"
#include "paint/canvas.hpp"

#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <string_view>

// Icons and pictures, decoded in another process and shared by all windows.
//
//     image::Handle icon = cache.request({.source = "firefox", .width = 24, .scale = 2},
//                                        [this] { damage(); });
//     ...
//     if (const auto *picture = icon.picture()) {
//         canvas.image(*picture, place, {}, 1, icon.symbolic() ? &text_color : nullptr);
//     }
//
// Pixels stay in memory as long as a handle needs them, and a while longer in
// case they are wanted again. So give up the handles of a window that hides.
namespace minnow::image {

struct Entry;
class Store;

struct Request {
    // The name of an icon, such as "firefox", or a file: "/home/me/cat.webp" or
    // "file:///home/me/cat.webp". Or a picture from another program, which has a
    // name such as "memory:5". See base/picture.hpp.
    std::string_view source = {};
    // The size on screen, before the monitor's scale. Icons are square and only
    // use the width. For pictures, 0 leaves a side free.
    int width = 0, height = 0;
    float scale = 1;
    // Names of icons are always Fit::icon.
    Fit fit = Fit::icon;
    // The color of the text around it, for icons that adapt to it, as many of
    // Breeze's do. All others ignore it and share the same pixels, also symbolic
    // icons: draw those with a tint.
    std::optional<paint::Color> color = {};
    // Another folder with icons. Tray icons may bring one.
    std::string_view folder = {};
    // If "battery-level-80" does not exist, try "battery-level" and "battery".
    bool generic = false;
};

enum class State : std::uint8_t {
    loading,
    ready,
    // There is no such icon or file.
    missing,
    // It exists, but cannot be shown. Handle::error() says why.
    failed,
};

// One use of a picture. Must be destroyed before the cache.
class Handle {
  public:
    Handle() noexcept = default;
    Handle(Handle &&other) noexcept;
    Handle &operator=(Handle &&other) noexcept;
    ~Handle();

    explicit operator bool() const noexcept { return entry_ != nullptr; }
    State state() const noexcept;
    // Null as long as there is nothing to draw. Stays valid until the next
    // `changed`. After a change of theme, the old picture stays until then.
    const paint::Image *picture() const noexcept;
    // The size of the file itself, for a layout that goes by it. 0 if not ready.
    int natural_width() const noexcept;
    int natural_height() const noexcept;
    // Whether only the shape counts, and the color comes from a tint.
    bool symbolic() const noexcept;
    // Empty unless the state is `failed`.
    const std::string &error() const noexcept;

  private:
    friend Store;
    Handle(Store &store, Entry &entry, std::uint32_t user) noexcept
        : store_(&store), entry_(&entry), user_(user) {}
    Store *store_ = nullptr;
    Entry *entry_ = nullptr;
    std::uint32_t user_ = 0;
};

struct CacheOptions {
    // The program that decodes. The installed one if empty.
    std::string helper;
    // Above this, unused pictures go, the longest unused first.
    std::size_t bytes = std::size_t{16} << 20;
    // Pictures in use may take more than that, but not more than this.
    std::size_t total_bytes = limits::image_total;
    // How long an unused picture may stay.
    Loop::Duration unused = std::chrono::minutes(1);
    // How long a missing or broken icon counts as such.
    Loop::Duration missing = std::chrono::minutes(1);
    // How long the helper waits for more work, and how long it may be silent.
    Loop::Duration linger = std::chrono::milliseconds(200);
    Loop::Duration patience = std::chrono::seconds(20);
};

class Cache {
  public:
    struct Usage {
        std::size_t pictures = 0, unused = 0, bytes = 0;
        bool helper_running = false;
    };

    explicit Cache(Loop &loop, CacheOptions options = {});
    ~Cache();
    Cache(const Cache &) = delete;
    Cache &operator=(const Cache &) = delete;

    // `changed` runs whenever the state or the picture changes, and never inside
    // of request(). If the picture is already here, the handle is ready at once.
    // It may do anything but destroy the cache.
    Handle request(const Request &request, std::function<void()> changed);
    // Pixels that another program sent. The handle is ready or failed at once.
    // The size is in real pixels, and nothing is shared or kept.
    Handle add(const RawImage &raw, const Target &target);

    // Loads all icons again that are in use. "hicolor" if never set.
    void set_icon_theme(std::string_view name);
    // Looks for all icons again, for example after a program was installed.
    void refresh();
    // Gives up everything that is not in use.
    void shrink();
    Usage usage() const noexcept;

  private:
    std::unique_ptr<Store> store_;
};

} // namespace minnow::image
