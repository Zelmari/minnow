#include "text/font.hpp"
#include "text/shaper.hpp"

#include <gtest/gtest.h>

#include <array>
#include <filesystem>
#include <string>

#include <hb-ot.h>

namespace {

using namespace minnow::text;

TEST(FontFinderTest, AnswersWithFontFiles) {
    FontFinder finder;
    const auto fonts = finder.match({.family = "sans-serif", .language = {}});
    ASSERT_FALSE(fonts.empty());
    for (const auto &font : fonts)
        EXPECT_TRUE(std::filesystem::is_regular_file(font.path)) << font.path;
    const auto bold = finder.match({.family = "sans-serif", .language = {}, .weight = 700});
    ASSERT_FALSE(bold.empty());
    EXPECT_NE(bold.front(), fonts.front());
}

TEST(FontFinderTest, NamesInAListAreTriedInOrder) {
    FontFinder finder;
    const auto mono = finder.match({.family = "monospace", .language = {}});
    ASSERT_FALSE(mono.empty());
    EXPECT_EQ(finder.match({.family = "No Such Font, monospace", .language = {}}), mono);
    EXPECT_EQ(finder.match({.family = " 'monospace' , sans-serif", .language = {}}), mono);
    EXPECT_FALSE(finder.match({.family = ",,\"\",", .language = {}}).empty());
}

TEST(FontFinderTest, CoverHasNoGaps) {
    FontFinder finder;
    for (const char32_t character :
         {U'ع', U'漢', U'ก', U'→', U'\U0001F600', U'\uE000', U'\U0010FFFF'}) {
        const auto answer = finder.cover({.family = "sans-serif", .language = {}}, character);
        ASSERT_FALSE(answer.ranges.empty());
        EXPECT_LE(answer.ranges.front().begin, character);
        EXPECT_GT(answer.ranges.back().end, character);
        for (std::size_t i = 0; i < answer.ranges.size(); ++i) {
            const auto &range = answer.ranges[i];
            EXPECT_LT(range.begin, range.end);
            EXPECT_TRUE(range.font == FontRange::none || range.font < answer.fonts.size());
            EXPECT_EQ(range.begin, i > 0 ? answer.ranges[i - 1].end : range.begin);
        }
    }
}

TEST(FontFinderTest, StartsAgainAfterClose) {
    FontFinder finder;
    const auto fonts = finder.match({.family = "sans-serif", .language = {}});
    finder.close();
    finder.close();
    EXPECT_EQ(finder.match({.family = "sans-serif", .language = {}}), fonts);
}

TEST(ScriptRangeTest, StaysInOneScript) {
    const auto arabic = script_range(U'ع');
    EXPECT_EQ(arabic.begin, U'\u0600');
    EXPECT_GE(arabic.end, U'\u06FF');
    EXPECT_LE(arabic.end, U'\u0700') << "Syriac comes after";
    const auto chinese = script_range(U'漢');
    EXPECT_LE(chinese.begin, U'\u4E00');
    EXPECT_GE(chinese.end, U'\u9FFF');
    for (const char32_t strange :
         {char32_t{0}, char32_t{0x10ffff}, char32_t{0x110000}, char32_t{0xffffffff}}) {
        const auto range = script_range(strange);
        EXPECT_LT(range.begin, range.end);
        EXPECT_LE(range.end, 0x110000U);
    }
}

TEST(FontBookTest, FindsFallbackFonts) {
    FontBook book;
    ASSERT_TRUE(book.ready());
    auto &family = book.family("sans-serif", 400, false);
    EXPECT_EQ(&book.family("sans-serif", 400, false), &family);
    const auto primary = book.primary(family, 13);
    ASSERT_TRUE(primary);
    EXPECT_TRUE(primary->covers_ascii());
    EXPECT_EQ(book.primary(family, 13), primary);
    EXPECT_NE(book.primary(family, 14), primary);
    EXPECT_EQ(book.primary(family, 14)->file(), primary->file()) << "sizes share the file";

    const auto chinese = book.fallback(family, 13, U'漢', HB_SCRIPT_HAN, "zh-cn");
    if (!chinese)
        GTEST_SKIP() << "no Chinese font";
    EXPECT_TRUE(chinese->covers(U'漢'));
    EXPECT_EQ(book.fallback(family, 13, U'字', HB_SCRIPT_HAN, "zh-cn"), chinese);
}

TEST(FontBookTest, CharactersWithoutAFont) {
    FontBook book;
    auto &family = book.family("sans-serif", 400, false);
    for (int i = 0; i < 1000; ++i)
        EXPECT_FALSE(book.fallback(family, 13, U'\U000E1234', HB_SCRIPT_UNKNOWN, ""));
}

TEST(FontBookTest, FontsRestAfterTwoQuietShrinks) {
    FontBook book;
    auto &family = book.family("sans-serif", 400, false);
    const auto font = book.primary(family, 13);
    const float space = font->metrics().space;
    for (int i = 0; i < 3; ++i)
        book.shrink();
    EXPECT_TRUE(font->covers('a'));
    EXPECT_EQ(font->metrics().space, space);
    EXPECT_EQ(book.primary(family, 13), font) << "it is still in use";
}

TEST(FontTest, RejectsWhatIsNotAFont) {
    FontSource source;
    for (const char *path : {"", "/nowhere", "/", "/dev/null", "/dev/zero", "/proc/self/exe"}) {
        source.path = path;
        EXPECT_FALSE(FontFile::open(source)) << path;
    }
}

TEST(FontTest, VariableFontsGetTheirWeight) {
    FontBook book;
    // Any variable font will do.
    for (const char *name : {"Adwaita Sans", "Cantarell", "Inter Variable", "Noto Sans CJK SC"}) {
        const auto light = book.primary(book.family(name, 300, false), 20);
        const auto heavy = book.primary(book.family(name, 800, false), 20);
        if (!light || light->axes().empty() || heavy->axes().empty())
            continue;
        EXPECT_NE(std::vector(light->axes().begin(), light->axes().end()),
                  std::vector(heavy->axes().begin(), heavy->axes().end()));
        hb_codepoint_t glyph = 0;
        hb_font_get_nominal_glyph(light->shaper(), 'm', &glyph);
        EXPECT_LT(hb_font_get_glyph_h_advance(light->shaper(), glyph),
                  hb_font_get_glyph_h_advance(heavy->shaper(), glyph));
        // Most fonts have no name for this weight.
        const auto normal = book.primary(book.family(name, 400, false), 20);
        const auto between = book.primary(book.family(name, 450, false), 20);
        EXPECT_LT(hb_font_get_glyph_h_advance(normal->shaper(), glyph),
                  hb_font_get_glyph_h_advance(between->shaper(), glyph));
        EXPECT_LT(hb_font_get_glyph_h_advance(between->shaper(), glyph),
                  hb_font_get_glyph_h_advance(heavy->shaper(), glyph));
        return;
    }
    GTEST_SKIP() << "no variable font";
}

TEST(ShaperTest, DirectionsAreCachedSeparately) {
    FontBook book;
    Shaper shaper(book);
    TextStyle style;
    style.family = &book.family("sans-serif", 400, false);
    style.font = book.primary(*style.family, 20);
    const auto shape = [&](bool right_to_left) {
        static constexpr std::array<char32_t, 1> characters{'('};
        static constexpr std::array<std::uint32_t, 2> offsets{0, 1};
        return shaper.shape_simple("(", characters, offsets, style, right_to_left);
    };
    const auto normal = shape(false);
    EXPECT_EQ(shape(false), normal);
    EXPECT_NE(shape(true)->glyphs.front().id, normal->glyphs.front().id) << "it is mirrored";
    shaper.shrink();
    EXPECT_NE(shape(false), normal);
}

TEST(LanguageTest, ScriptsHaveALanguage) {
    EXPECT_FALSE(language_of(HB_SCRIPT_ARABIC).empty());
    EXPECT_EQ(language_of(HB_SCRIPT_THAI), "th");
    EXPECT_EQ(language_of(HB_SCRIPT_LATIN), user_language());
}

} // namespace
