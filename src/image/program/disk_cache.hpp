#pragma once

#include "base/fd.hpp"
#include "image/pixels.hpp"

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>

namespace minnow::image {

// Decoded icons in $XDG_CACHE_HOME/minnow/images, one file each. Files appear
// complete or not at all, and a damaged one counts as missing.
class DiskCache {
  public:
    struct Picture {
        Pixels pixels;
        int natural_width = 0, natural_height = 0;
        std::uint8_t flags = 0;
    };

    // Opens or creates the folder. Without one, nothing is ever found.
    explicit DiskCache(std::string folder, std::size_t limit = std::size_t{16} << 20);
    static std::string default_folder();

    const std::string &folder() const noexcept { return folder_; }
    // The key has to contain everything that affects the pixels.
    // Without `wait`, only what the kernel has in memory is found.
    std::optional<Picture> load(std::string_view key, bool wait = true) const;
    void store(std::string_view key, const Picture &picture);
    // Deletes the files that were not needed for the longest time if there are
    // too many. Does nothing if nothing was stored.
    void clean();

  private:
    std::string folder_;
    std::size_t limit_;
    Fd directory_;
    unsigned stored_ = 0;
};

} // namespace minnow::image
