#pragma once

#include <cstddef>
#include <string>
#include <string_view>

namespace minnow {

// Makes text from another program safe to show on one line: valid UTF-8, at
// most limit bytes, and never cut inside a character. Broken bytes become
// U+FFFD, and control characters such as line breaks become spaces.
std::string clean_line(std::string_view text, std::size_t limit);
// The same for text that must not mislead: invisible format characters, such as
// U+200B, and those that change the direction of the text after them, such as
// U+200F and U+202E, become U+FFFD. Emoji joined with U+200D come apart.
std::string clean_honest_line(std::string_view text, std::size_t limit);
// The same as clean_line() for text of several lines, which keeps its line breaks.
std::string clean_text(std::string_view text, std::size_t limit);

} // namespace minnow
