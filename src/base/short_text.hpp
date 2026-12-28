#pragma once

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <string_view>

namespace minnow {

// A constant text of at most `limit` bytes, stored in place, for tables of names. The loader
// writes the address of everything a table points to into it, which gives each process its own
// copy of the table. One without pointers is read from the file when somebody needs it.
template <std::size_t limit>
    requires(limit <= UINT8_MAX)
class ShortText {
  public:
    constexpr ShortText() noexcept = default;
    template <std::size_t length>
        requires(length <= limit + 1)
    consteval ShortText(const char (&text)[length]) : ShortText(std::string_view(text)) {}
    consteval explicit ShortText(std::string_view text)
        : size_(static_cast<std::uint8_t>(text.size())) {
        std::ranges::copy(text, text_); // does not compile if it is too long
    }

    constexpr operator std::string_view() const noexcept { return {text_, size_}; }
    friend constexpr bool operator==(const ShortText &text, std::string_view other) noexcept {
        return std::string_view(text) == other;
    }

  private:
    std::uint8_t size_ = 0;
    char text_[limit] = {};
};

} // namespace minnow
