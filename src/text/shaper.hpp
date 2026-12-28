#pragma once

#include "text/font.hpp"

#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <vector>

// Turns characters into glyphs with HarfBuzz.
namespace minnow::text {

struct ShapedGlyph {
    static constexpr float offset_unit = 1.0F / 32;

    std::uint32_t id;
    std::uint32_t cluster; // the byte in the run whose character it belongs to
    float advance;
    std::int16_t x, y; // moves the glyph, in units of offset_unit; y points up
};

// Characters that share a font, a script and a direction.
struct ShapedRun {
    std::shared_ptr<const Font> font;
    std::vector<ShapedGlyph> glyphs; // from left to right
    float width = 0;
    float spacing = 0; // added to the right of each character
    // How far the glyphs reach above and below the baseline. Only for fallback
    // fonts, whose glyphs may not fit into a line made for the main font.
    float ascent = 0, descent = 0;
    float reach = 0; // how far glyphs are moved from their place, such as marks
    bool right_to_left = false;
};

// Part of a paragraph, in characters. Without a run it is a tab.
struct ShapedItem {
    std::uint32_t begin, end;
    std::shared_ptr<const ShapedRun> run;
};

// What the look of a character means for its font.
struct TextStyle {
    FontFamily *family = nullptr;
    std::shared_ptr<const Font> font; // null if there are no fonts at all
    float size = 0;
    float spacing = 0;

    bool shapes_like(const TextStyle &other) const noexcept {
        return family == other.family && font == other.font && spacing == other.spacing;
    }
};

// A paragraph and what is known about its characters. All spans cover the whole
// text, and `begin` and `end` choose the paragraph.
struct Paragraph {
    std::string_view text;
    std::span<const char32_t> characters;
    std::span<const std::uint32_t> offsets;  // of each character in text, and its size
    std::span<const std::uint8_t> bounds;    // from find_graphemes(); empty: each character is one
    std::span<const std::uint8_t> levels;    // empty: all are 0
    std::span<const std::uint16_t> style_of; // empty: all have the first style
    std::span<const TextStyle> styles;
    std::uint32_t begin = 0, end = 0;
};

class Shaper {
  public:
    explicit Shaper(FontBook &fonts);

    // Appends the parts of a paragraph in the order of the text.
    void shape(const Paragraph &paragraph, std::vector<ShapedItem> &items);
    // One run in the main font of a style.
    std::shared_ptr<const ShapedRun> shape_simple(std::string_view text,
                                                  std::span<const char32_t> characters,
                                                  std::span<const std::uint32_t> offsets,
                                                  const TextStyle &style, bool right_to_left);
    // Frees the working memory, and with shrink() also the shaped runs.
    void release_memory() noexcept;
    void shrink() noexcept;

  private:
    struct Request {
        std::shared_ptr<const Font> font;
        hb_script_t script;
        std::string_view language;
        float spacing;
        bool right_to_left;
        bool fallback;
        std::uint32_t begin, end;
    };
    struct CachedRun : ShapedRun {
        std::string text;
        hb_script_t script = HB_SCRIPT_INVALID;
        hb_language_t language = HB_LANGUAGE_INVALID;
    };

    std::shared_ptr<const ShapedRun> run(const Paragraph &paragraph, const Request &request);
    void fill(const Paragraph &paragraph, const Request &request, hb_language_t language,
              bool in_context, ShapedRun &result);
    void find_scripts(const Paragraph &paragraph);
    std::shared_ptr<const Font> choose_font(const TextStyle &style,
                                            std::span<const char32_t> cluster, hb_script_t script,
                                            std::string_view language, const Font *previous);

    FontBook &fonts_;
    HarfBuzzPointer<hb_buffer_t> buffer_;
    std::vector<hb_script_t> scripts_;
    std::string_view han_language_;
    static constexpr std::size_t cached_runs = 128, longest_cached = 256;
    std::array<std::shared_ptr<const CachedRun>, cached_runs> cache_;
};

} // namespace minnow::text
