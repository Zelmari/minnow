#pragma once

#include <cstdint>
#include <memory>
#include <span>

// The order of text that mixes left-to-right and right-to-left scripts, by the Unicode
// Bidirectional Algorithm (UAX #9). Each character gets a level: even ones run left to right, odd
// ones right to left, and higher levels are nested inside lower ones.
//
// To show a paragraph: get the levels, break it into lines, call reset_trailing_levels for each
// line, split it into runs of the same level, and place the runs in visual_order.
namespace minnow::text {

enum class Direction : std::uint8_t { automatic, left_to_right, right_to_left };

// False if every level is 0 in a left-to-right paragraph, as in most text. Much faster than
// asking for the levels.
bool needs_bidi(std::span<const char32_t> text) noexcept;

// Keeps its working memory for the next paragraph.
class Bidi {
  public:
    Bidi() noexcept;
    ~Bidi();
    Bidi(Bidi &&) noexcept;
    Bidi &operator=(Bidi &&) noexcept;

    // Fills in a level for each character and returns the level of the paragraph, 0 or 1. The
    // text is one paragraph, with or without the newline that ends it. An automatic direction
    // comes from the first letter; `neutral` is the level if there is none.
    std::uint8_t levels(std::span<const char32_t> text, Direction direction, std::uint8_t neutral,
                        std::span<std::uint8_t> levels);
    // Frees the working memory.
    void release() noexcept;

  private:
    struct Work;
    std::unique_ptr<Work> work_;
};

// Spaces at the end of a line and before tabs go where the paragraph ends (rule L1).
void reset_trailing_levels(std::span<const char32_t> line, std::uint8_t paragraph_level,
                           std::span<std::uint8_t> levels) noexcept;

// order[i] is the run shown at place i, counted from the left (rule L2).
void visual_order(std::span<const std::uint8_t> run_levels,
                  std::span<std::uint32_t> order) noexcept;

} // namespace minnow::text
