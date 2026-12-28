#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace minnow {

// Text in which some parts look different or can be clicked. The marks are in
// order and do not overlap.
struct MarkedText {
    enum Style : std::uint8_t { bold = 1, italic = 2, underline = 4 };
    struct Mark {
        // Bytes of the text, from the first to before the last.
        std::uint16_t begin = 0, end = 0;
        std::uint8_t style = 0;
        // Counts from 1 in links. 0 is no link.
        std::uint8_t link = 0;
        bool operator==(const Mark &) const = default;
    };
    std::string text;
    std::vector<Mark> marks;
    std::vector<std::string> links;
    bool operator==(const MarkedText &) const = default;

    static constexpr std::size_t max_marks = 64;
    static constexpr std::size_t max_link = 2048;
};

// Reads the text of a notification. It knows <b>, <i>, <u>, <a href="">, and
// <br>, shows the alt text of <img>, and turns &lt; and the like into
// characters. Everything else stays as it is, because many programs send text
// that was never meant to be markup. Links lead to web pages and mail
// addresses, nothing else, and what could make them look like another one is
// written as %E2%80%AE. The result is valid UTF-8 of at most limit bytes,
// which must be less than 65536.
MarkedText read_markup(std::string_view markup, std::size_t limit);

} // namespace minnow
