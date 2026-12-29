#pragma once

#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

namespace minnow {

// Begins the name of a still picture of a window in a config. The rest is its
// identifier in ext_foreign_toplevel_list_v1. Live ones are in gpu_reason.hpp.
inline constexpr std::string_view still_prefix = "picture:";

// What a config says about still pictures of windows with ui.defaults. Minnow's own
// values are in src/ui/defaults.toml.
struct WindowPictureSettings {
    float memory;   // the most for all that are shown, in MiB
    float at_once;  // how many windows are asked at the same time
    float patience; // seconds until a window that does not answer has no picture
    bool operator==(const WindowPictureSettings &) const = default;
};

// Premultiplied ARGB, row by row.
struct Pixels {
    int width = 0;
    int height = 0;
    std::vector<std::uint32_t> data;
    bool operator==(const Pixels &) const = default;
};

// A picture that another program sent, such as a tray icon. Its name is short
// text such as "memory:5", so a config can use it like the name of an icon. It
// can be found under that name for as long as somebody keeps the picture.
class Picture {
  public:
    struct Content {
        // Look for this in the icon theme first, and in this folder, which is a
        // theme of its own or just has the files in it.
        std::string icon = {};
        std::string folder = {};
        // Then use these pixels, or this file, which is not decoded yet.
        std::shared_ptr<const Pixels> pixels = {};
        std::vector<std::uint8_t> file = {};
    };
    static std::shared_ptr<const Picture> create(Content content);
    // Null if there is no such picture any more.
    static std::shared_ptr<const Picture> find(std::string_view name);
    ~Picture();
    Picture(const Picture &) = delete;
    Picture &operator=(const Picture &) = delete;

    const std::string &name() const noexcept { return name_; }
    const Content &content() const noexcept { return content_; }

  private:
    Picture(std::string name, Content content) noexcept
        : name_(std::move(name)), content_(std::move(content)) {}
    std::string name_;
    Content content_;
};

} // namespace minnow
