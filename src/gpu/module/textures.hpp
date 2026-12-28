#pragma once

#include "gpu/module/gl.hpp"
#include "paint/canvas.hpp"

#include <cstddef>
#include <cstdint>
#include <memory>
#include <unordered_map>
#include <vector>

namespace minnow::gpu {

// Copies of glyphs and images in graphics memory. Small ones share a texture. What
// has not been used for the longest time is dropped when there is too much.
class Textures {
  public:
    explicit Textures(std::size_t limit) noexcept : limit_(limit) {}

    // Where a copy is. The texture is 0 if there is no memory for it.
    struct Item {
        GLuint texture = 0;
        int x = 0, y = 0;
    };
    Item glyph(const paint::GlyphImage &image);
    Item image(const paint::Image &image);

    // Nothing is dropped that was asked for since the last call of this.
    void next_drawing() noexcept { now_++; }
    // Keeps to the limit, and forgets what cannot be recognized the next time.
    void end_frame() noexcept;
    void clear() noexcept;
    std::size_t memory() const noexcept { return bytes_; }

  private:
    enum class Kind : std::uint8_t { coverage, glyph, image };
    struct Key {
        std::uint64_t id;
        Kind kind;
        bool operator==(const Key &) const = default;
    };
    struct Hash {
        std::size_t operator()(const Key &key) const noexcept {
            return static_cast<std::size_t>(key.id * 3 + static_cast<std::uint64_t>(key.kind));
        }
    };
    struct Shelf {
        int y, height, used;
    };
    struct Page {
        Texture texture;
        bool colored;
        bool shared;       // or for a single picture
        bool once = false; // it has no id
        int bottom = 0;    // of the last shelf
        std::vector<Shelf> shelves{};
        std::size_t bytes = 0;
        std::uint64_t used = 0;
    };
    struct Entry {
        Page *page;
        int x, y;
        int width, height;
    };
    struct Source {
        const void *data;
        int width, height, stride; // in pixels
        bool colored;
    };

    Item find(const Key &key, const Source &source);
    Page &add_page(int width, int height, bool colored, bool shared);
    static bool place(Page &page, int width, int height, Entry &entry);
    void drop_until(std::size_t limit) noexcept;

    std::size_t limit_, bytes_ = 0;
    std::uint64_t now_ = 1;
    std::vector<std::unique_ptr<Page>> pages_;
    std::unordered_map<Key, Entry, Hash> entries_;
};

} // namespace minnow::gpu
