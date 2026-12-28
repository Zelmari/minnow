#pragma once

#include "base/error.hpp"
#include "base/loop.hpp"
#include "paint/canvas.hpp"

#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <vector>

// Text in any language. Positions inside a text are byte offsets into its UTF-8.
// Sizes are in real pixels. Broken UTF-8 is shown as replacement characters, and
// only the first 256 KiB of a text are used.
//
//   auto engine = Engine::create();
//   auto title = (*engine)->layout("main.cpp", {.size = 13}, {.max_width = 200});
//   title->draw(canvas, {8, 6}, white);
//
// An engine takes about 7 ms to create, because it looks for fonts. A layout
// takes 0.1 to 2 µs for a label, so make a new one whenever something changes.
namespace minnow::text {

struct Style {
    // A list like "Inter, sans-serif" is tried in order. Characters that the font
    // lacks come from another font that has them, and emoji from an emoji font.
    std::string family = "sans-serif";
    float size = 13;
    int weight = 400; // 100 to 900
    bool italic = false;
    bool underline = false;
    bool strikethrough = false;
    float letter_spacing = 0; // not for scripts with joined letters, such as Arabic
    bool operator==(const Style &) const = default;
};

// Part of a text with another style or color. If spans overlap, the last one counts.
struct Span {
    std::size_t begin = 0, end = 0;
    Style style{};
    paint::Color color{};
    bool has_color = false;
    // Behind the letters, as high as their font.
    paint::Color background{0, 0, 0, 0};
};

// `word` breaks between words, and inside a word only if it does not fit on a line
// of its own. `anywhere` breaks between any two characters. A newline always breaks.
enum class Wrap : std::uint8_t { none, word, anywhere };
// Where to put an ellipsis when the text does not fit. In the last line that is
// allowed, this is about all the text that is left. If text after a newline is
// hidden, the ellipsis is always at the end.
enum class Shorten : std::uint8_t { none, end, middle, start };
// Start and end follow the direction of the text.
enum class Align : std::uint8_t { start, center, end, left, right };

struct Options {
    // 0: no limit. Below 0: no room at all. Lines are aligned within this width, or
    // without a limit within the widest line.
    float max_width = 0;
    int max_lines = 0; // 0: no limit
    Wrap wrap = Wrap::none;
    Shorten shorten = Shorten::end; // when it does not fit
    // The ellipsis, of up to 16 characters. If the font does not have all of them,
    // it is three dots. Has to live as long as the call.
    std::string_view ellipsis = "\u2026";
    Align align = Align::start;
    // A factor of the size. 0: from the font, and more if a character from another
    // font needs it.
    float line_height = 0;
    float tab_width = 8; // in spaces
};

// A text that is ready to draw. It stays valid when the engine drops caches or
// is gone. Only letters can go missing, see Engine::on_outdated().
class Layout {
  public:
    virtual ~Layout() = default;
    // Of the widest line, not of the room it was given.
    virtual float width() const noexcept = 0;
    virtual float height() const noexcept = 0;
    // From the top to the baseline of the first line.
    virtual float baseline() const noexcept = 0;
    virtual int lines() const noexcept = 0;
    // Whether some of the text is not shown.
    virtual bool shortened() const noexcept = 0;
    // Lines start on whole pixels, letters on quarters of a pixel. The color is for
    // text without a color of its own.
    virtual void draw(paint::Canvas &canvas, paint::Point top_left, paint::Color color) = 0;

    // The number of the span whose letters are at a point, relative to the top left
    // corner, or -1. An ellipsis belongs to the letters next to it.
    virtual int span_at(paint::Point point) const noexcept = 0;

    // For text entry and selection, relative to the top left corner. Any offset
    // is accepted, and moves to the start of its character.
    virtual std::size_t offset_at(paint::Point point) const = 0;
    // As high as the line, without a width.
    virtual paint::Rect caret(std::size_t offset) const = 0;
    // One or more parts for each line, from left to right.
    virtual std::vector<paint::Rect> selection(std::size_t begin, std::size_t end) const = 0;
    // left and right follow what is seen, also in right-to-left text. word_left goes
    // to the start of a word and word_right to its end, or the other way round if
    // the paragraph runs from right to left.
    enum class Move : std::uint8_t {
        left,
        right,
        up,
        down,
        word_left,
        word_right,
        line_start,
        line_end
    };
    virtual std::size_t moved(std::size_t offset, Move move) const = 0;
};

// Shared by all windows. Keeps fonts, shaped text and glyphs in limited caches.
// It has no timers and no threads. A child process that finds fonts lives until
// the next draw() or shrink().
class Engine {
  public:
    // Fails if there are no fonts.
    static Result<std::unique_ptr<Engine>> create();
    virtual ~Engine() = default;

    virtual std::unique_ptr<Layout> layout(std::string_view text, const Style &style,
                                           const Options &options,
                                           std::span<const Span> spans = {}) = 0;
    // Frees what has not been used since the last call. Everything still works
    // afterwards. Call it when nothing has changed for a while.
    virtual void shrink() noexcept = 0;
    // Tells it to look for fonts again, after some were installed or removed. As in
    // create(), the next text may have to wait for Fontconfig.
    virtual void fonts_changed() = 0;
    // Calls changed from the loop when layouts should be made again: because the file
    // of a font was written to and they miss letters, which only drawing or making a
    // layout notices, or because Fontconfig answered so late that they have another
    // font. Nothing is called after the engine is gone.
    virtual void on_outdated(Loop & /*loop*/, std::function<void()> /*changed*/) {}
};

} // namespace minnow::text
