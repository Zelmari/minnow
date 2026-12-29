#include "base/utf8.hpp"

#include <gtest/gtest.h>
#include <string>

namespace minnow {
namespace {

using namespace std::string_literals;

TEST(CleanLine, KeepsValidText) {
    EXPECT_EQ(clean_line("", 10), "");
    EXPECT_EQ(clean_line("a \u00e9 \u65e5 \U0001f600", 100), "a \u00e9 \u65e5 \U0001f600");
    EXPECT_EQ(clean_line("\U0010ffff", 100), "\U0010ffff");
}

TEST(CleanLine, NeverCutsInsideACharacter) {
    EXPECT_EQ(clean_line("abc", 2), "ab");
    EXPECT_EQ(clean_line("abc", 0), "");
    EXPECT_EQ(clean_line("a\u65e5b", 3), "a");
    EXPECT_EQ(clean_line("a\u65e5b", 4), "a\u65e5");
    // The replacement for a broken byte is longer than the byte.
    EXPECT_EQ(clean_line("ab\xff", 4), "ab");
}

TEST(CleanLine, ReplacesBrokenBytes) {
    EXPECT_EQ(clean_line("a\xff z", 100), "a\ufffd z");
    EXPECT_EQ(clean_line("\xe6\x97", 100), "\ufffd");
    EXPECT_EQ(clean_line("\xe6\x97x", 100), "\ufffdx");
    EXPECT_EQ(clean_line("\x80\x80", 100), "\ufffd\ufffd");
    EXPECT_EQ(clean_line("\xf0\x9f\x98", 100), "\ufffd");
    // Overlong, a surrogate, and too large.
    EXPECT_EQ(clean_line("\xc0\xaf", 100), "\ufffd\ufffd");
    EXPECT_EQ(clean_line("\xe0\x80\xaf", 100), "\ufffd\ufffd\ufffd");
    EXPECT_EQ(clean_line("\xed\xa0\x80", 100), "\ufffd\ufffd\ufffd");
    EXPECT_EQ(clean_line("\xf4\x90\x80\x80", 100), "\ufffd\ufffd\ufffd\ufffd");
}

TEST(CleanLine, TurnsControlCharactersIntoSpaces) {
    EXPECT_EQ(clean_line("a\nb\tc\x1b[1m\x7f", 100), "a b c [1m ");
    EXPECT_EQ(clean_line("a\0b"s, 100), "a b");
    EXPECT_EQ(clean_line("a\u0085b\u00a0c", 100), "a b\u00a0c");
}

TEST(CleanText, KeepsLineBreaks) {
    EXPECT_EQ(clean_text("a\nb\r\tc\xff\n", 100), "a\nb  c\ufffd\n");
    EXPECT_EQ(clean_text("a\nb", 2), "a\n");
}

TEST(CleanLine, CanKeepTheDirection) {
    EXPECT_EQ(clean_honest_line("\u202a\u202b\u202c\u202d\u202e", 100),
              "\ufffd\ufffd\ufffd\ufffd\ufffd");
    EXPECT_EQ(clean_honest_line("\u2066\u2067\u2068\u2069", 100), "\ufffd\ufffd\ufffd\ufffd");
    // Marks are enough to move neutral characters such as "/" and digits.
    EXPECT_EQ(clean_honest_line("a\u200eb\u200fc\u061cd", 100), "a\ufffdb\ufffdc\ufffdd");
    EXPECT_EQ(clean_honest_line("a\nb\u2028c\u2029d\xff", 100), "a b c d\ufffd");
    EXPECT_EQ(clean_line("\u202e\u200f", 100), "\u202e\u200f");
}

// Each one could hide a difference, as in "/usr/bin/pk\u200bexec".
TEST(CleanLine, ShowsInvisibleFormatCharacters) {
    for (const std::string_view format :
         {"\u00ad",     "\u0600",     "\u0605",     "\u06dd",     "\u070f",     "\u0890",
          "\u08e2",     "\u180e",     "\u200b",     "\u200c",     "\u200d",     "\u2060",
          "\u2064",     "\u206a",     "\u206f",     "\ufeff",     "\ufff9",     "\ufffb",
          "\U000110bd", "\U000110cd", "\U00013430", "\U0001343f", "\U0001bca0", "\U0001bca3",
          "\U0001d173", "\U0001d17a", "\U000e0001", "\U000e0020", "\U000e007f"}) {
        SCOPED_TRACE(testing::PrintToString(std::string(format)));
        EXPECT_EQ(clean_honest_line("a" + std::string(format) + "b", 100), "a\ufffdb");
        EXPECT_EQ(clean_line(format, 100), format);
    }
    // Their neighbours stay, and so do letters with the same first bytes.
    for (const std::string_view other :
         {"\u00ac",     "\u00ae",     "\u05ff",     "\u0606",     "\u061b",     "\u061d",
          "\u200a",     "\u2010",     "\u2030",     "\u2065",     "\u2070",     "\ufefe",
          "\ufff8",     "\ufffc",     "\ufffd",     "\U000110bc", "\U00013440", "\U0001d172",
          "\U0001d17b", "\U000e0000", "\U000e0002", "\U000e001f", "\U000e0080", "\U0010ffff",
          "\u00e9",     "\u4e2d"}) {
        SCOPED_TRACE(testing::PrintToString(std::string(other)));
        EXPECT_EQ(clean_honest_line(other, 100), other);
    }
}

} // namespace
} // namespace minnow
