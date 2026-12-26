#pragma once

#include "paint/canvas.hpp"
#include "text/font.hpp"

#include <cstddef>
#include <cstdint>
#include <memory>
#include <unordered_map>
#include <vector>

typedef struct FT_FaceRec_ *FT_Face;

// Pictures of glyphs, drawn with FreeType and kept for the next time.
namespace minnow::text {

struct Glyph {
    paint::GlyphImage image;
    int left = 0, top = 0; // from the pen on the baseline to the top left pixel; top points up
    std::uint32_t used = 0;
    std::unique_ptr<std::uint8_t[]> pixels;
};

// No glyph is wider or higher than this, or reaches farther from its place. Such ones
// come from broken fonts and are left out.
constexpr float largest_glyph(const Font &font) {
    return 64 + 16 * font.size();
}

class GlyphCache {
  public:
    static constexpr std::size_t most_bytes = std::size_t{768} << 10;
    // Glyphs from the last seconds are probably on the screen, and the next frame
    // needs them again. They may take this much, about a 4K monitor full of emoji.
    static constexpr std::size_t most_recent_bytes = std::size_t{32} << 20;
    static constexpr std::uint64_t recent_ms = 5000;

    GlyphCache();
    ~GlyphCache();
    GlyphCache(const GlyphCache &) = delete;
    GlyphCache &operator=(const GlyphCache &) = delete;

    // The glyph shifted right by quarters of a pixel, 0 to 3. The color matters
    // only for the few color fonts that use it. Never null, but the image is
    // empty if there is nothing to draw. Valid until finish_drawing().
    const Glyph *find(const std::shared_ptr<const Font> &font, std::uint32_t glyph,
                      unsigned quarter, paint::Color color);
    // Drops the glyphs used least recently if there are too many, and closes
    // fonts that take much memory in FreeType. Needs the time in milliseconds.
    void finish_drawing(std::uint64_t now) noexcept;
    // Drops glyphs that were not drawn since the last call, and FreeType itself. Also
    // recent ones if there are too many, because there may never be another call.
    void shrink() noexcept;
    void clear() noexcept;
    std::size_t bytes() const noexcept { return bytes_; }

  private:
    struct Key {
        std::uint32_t font, glyph, color;
        bool operator==(const Key &) const = default;
    };
    struct Hash {
        std::size_t operator()(const Key &key) const noexcept;
    };
    struct Face {
        std::shared_ptr<const FontFile> file;
        FT_Face face;
        std::uint32_t axes_of; // the font whose axes are set
    };
    struct FreeType;
    struct ColorPainter;

    Glyph draw(const std::shared_ptr<const Font> &font, std::uint32_t glyph, unsigned quarter,
               paint::Color color);
    FT_Face open(const Font &font);
    bool draw_paint(const Font &font, std::uint32_t glyph, paint::Color color, Glyph &result);
    void release() noexcept;
    template <typename Condition> void drop(Condition condition) noexcept;
    void drop_oldest(std::uint32_t before) noexcept;

    std::unordered_map<Key, Glyph, Hash> glyphs_;
    std::size_t bytes_ = 0;
    std::uint32_t clock_ = 1, last_shrink_ = 0;
    // Glyphs used since recent_ are from this period or the one before.
    std::uint32_t recent_ = 1, period_ = 1;
    std::uint32_t only_recent_ = 0; // recent_ when nothing older was left
    std::uint64_t period_began_ = 0;
    std::uint64_t last_id_ = 0;
    std::unique_ptr<FreeType> freetype_;
    std::vector<Face> faces_;
    std::unique_ptr<ColorPainter> color_painter_;
};

} // namespace minnow::text
