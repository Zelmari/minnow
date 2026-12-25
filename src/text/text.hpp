#pragma once

#include "base/error.hpp"
#include "paint/canvas.hpp"

#include <cstddef>
#include <cstdint>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <vector>

// Text in any language. Positions inside a text are byte offsets into its UTF-8.
// Sizes are in real pixels. Broken UTF-8 is shown as replacement characters.
namespace minnow::text {

struct Style {
    std::string family = "sans-serif"; // a list like "Inter, sans-serif" is tried in order
    float size = 13;
    int weight = 400; // 100 to 900
    bool italic = false;
    bool underline = false;
    bool strikethrough = false;
    float letter_spacing = 0;
    bool operator==(const Style &) const = default;
};

// Part of a text with another style or color.
struct Span {
    std::size_t begin = 0, end = 0;
    Style style{};
    paint::Color color{};
    bool has_color = false;
};

enum class Wrap : std::uint8_t { none, word, anywhere };
enum class Shorten : std::uint8_t { none, end, middle, start };
// Start and end follow the direction of the text.
enum class Align : std::uint8_t { start, center, end, left, right };

struct Options {
    float max_width = 0; // 0: no limit
    int max_lines = 0;   // 0: no limit
    Wrap wrap = Wrap::none;
    Shorten shorten = Shorten::end; // when it does not fit
    Align align = Align::start;
    float line_height = 0; // a factor of the size; 0: from the font
};

// A text that is ready to draw. It stays valid when the engine drops caches.
class Layout {
  public:
    virtual ~Layout() = default;
    virtual float width() const noexcept = 0;
    virtual float height() const noexcept = 0;
    // From the top to the baseline of the first line.
    virtual float baseline() const noexcept = 0;
    virtual int lines() const noexcept = 0;
    virtual bool shortened() const noexcept = 0;
    virtual void draw(paint::Canvas &canvas, paint::Point top_left, paint::Color color) = 0;

    // For text entry and selection.
    virtual std::size_t offset_at(paint::Point point) const = 0;
    virtual paint::Rect caret(std::size_t offset) const = 0;
    virtual std::vector<paint::Rect> selection(std::size_t begin, std::size_t end) const = 0;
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
class Engine {
  public:
    static Result<std::unique_ptr<Engine>> create();
    virtual ~Engine() = default;

    virtual std::unique_ptr<Layout> layout(std::string_view text, const Style &style,
                                           const Options &options,
                                           std::span<const Span> spans = {}) = 0;
    // Frees what has not been used lately. Everything still works afterwards.
    virtual void shrink() noexcept = 0;
    // Tells it to look for fonts again, after some were installed or removed.
    virtual void fonts_changed() = 0;
};

} // namespace minnow::text
