#pragma once

#include "text/glyphs.hpp"
#include "text/shaper.hpp"
#include "text/text.hpp"

#include <cstddef>
#include <cstdint>
#include <memory>
#include <span>
#include <string>
#include <vector>

namespace minnow::text {

// What the engine shares with its layouts, so that a layout may outlive it.
struct Shared {
    FontBook fonts;
    GlyphCache glyphs;
};

// The lines of a text, made by the engine. Offsets are bytes of the text.
class FinishedLayout final : public Layout {
  public:
    // How characters are drawn, apart from their font.
    struct Look {
        paint::Color color;
        bool has_color = false, underline = false, strikethrough = false;
        float underline_y = 0, underline_size = 0;
        float strikethrough_y = 0, strikethrough_size = 0;
        bool operator==(const Look &) const = default;
    };
    // What only spans have. The first look is the one of the text around them.
    struct SpanLook {
        paint::Color background;
        float ascent = 0, descent = 0; // of the font
        int span = 0;
    };
    // Characters next to each other on a line that are drawn in one go.
    struct Piece {
        std::shared_ptr<const ShapedRun> run; // null for tabs and hidden spaces
        std::uint32_t run_begin = 0;          // where the run starts in the text
        std::uint32_t begin = 0, end = 0;
        std::uint32_t first_glyph = 0, last_glyph = 0; // last is not included
        float x = 0, width = 0;                        // from the start of the line
        std::uint16_t look = 0;
        std::uint8_t level = 0; // odd: from right to left
        bool ellipsis = false;  // stands for the characters from begin to end
    };
    struct Line {
        std::uint32_t begin = 0, end = 0;
        std::uint32_t first_piece = 0, last_piece = 0; // from left to right
        float x = 0, width = 0;
        float top = 0, height = 0;
        float baseline = 0;     // from the top of the layout
        std::uint8_t level = 0; // of the paragraph
        bool wrapped = false;   // the text goes on in the next line without a newline
    };

    float width() const noexcept override { return width_; }
    float height() const noexcept override { return height_; }
    float baseline() const noexcept override { return lines_.front().baseline; }
    int lines() const noexcept override { return static_cast<int>(lines_.size()); }
    bool shortened() const noexcept override { return shortened_; }
    void draw(paint::Canvas &canvas, paint::Point top_left, paint::Color color) override;
    int span_at(paint::Point point) const noexcept override;
    std::size_t offset_at(paint::Point point) const override;
    paint::Rect caret(std::size_t offset) const override;
    std::vector<paint::Rect> selection(std::size_t begin, std::size_t end) const override;
    std::size_t moved(std::size_t offset, Move move) const override;

    // Filled in by the engine. There is always at least one line.
    std::shared_ptr<Shared> shared_;
    std::string text_;
    std::vector<Look> looks_;
    std::vector<Piece> pieces_;
    std::vector<Line> lines_;
    float width_ = 0, height_ = 0;
    float reach_ = 0; // nothing is drawn farther than this from its place on the baseline
    bool shortened_ = false;
    // For each look after the first. Null without spans, as in most texts.
    std::unique_ptr<std::vector<SpanLook>> spans_;

  private:
    // A place for the caret. Every offset has one place, even where text of
    // both directions meets, so moving never gets stuck.
    struct Stop {
        std::uint32_t offset;
        float x;
    };

    std::span<const Piece> pieces(const Line &line) const noexcept {
        return std::span(pieces_).subspan(line.first_piece, line.last_piece - line.first_piece);
    }
    void draw_backgrounds(paint::Canvas &canvas, paint::Point top_left) const;
    std::vector<std::uint32_t> characters(const Line &line) const;
    std::vector<Stop> stops(const Line &line) const; // in the order of the text
    std::size_t line_of(std::size_t offset) const noexcept;
    std::size_t line_at(float y) const noexcept;
    std::size_t word_from(std::size_t offset, bool forward) const;
};

} // namespace minnow::text
