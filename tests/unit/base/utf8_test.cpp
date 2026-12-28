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
    // Marks that belong to a language stay, and so does everything next to the others.
    EXPECT_EQ(clean_honest_line("a\u200fb\u061cc \u2029\u2030\u2065\u206a", 100),
              "a\u200fb\u061cc  \u2030\u2065\u206a");
    EXPECT_EQ(clean_honest_line("\u202a\u202b\u202c\u202d\u202e", 100),
              "\ufffd\ufffd\ufffd\ufffd\ufffd");
    EXPECT_EQ(clean_honest_line("\u2066\u2067\u2068\u2069", 100), "\ufffd\ufffd\ufffd\ufffd");
    EXPECT_EQ(clean_honest_line("a\nb\u2028c\xff", 100), "a b c\ufffd");
    EXPECT_EQ(clean_line("\u202e", 100), "\u202e");
}

} // namespace
} // namespace minnow
