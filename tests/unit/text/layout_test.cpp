#include "paint/raster.hpp"
#include "test_canvas.hpp"
#include "text/text.hpp"

#include <gtest/gtest.h>

#include <algorithm>
#include <cerrno>
#include <cmath>
#include <random>
#include <set>
#include <string>
#include <vector>

#include <sys/wait.h>

namespace {

using namespace minnow;
using namespace minnow::text;
using Move = Layout::Move;

constexpr paint::Color white{255, 255, 255, 255};
constexpr paint::Color red{255, 0, 0, 255};
constexpr std::string_view family_emoji = "\U0001F468‍\U0001F469‍\U0001F467";

class LayoutTest : public testing::Test {
  protected:
    static void SetUpTestSuite() {
        auto created = Engine::create();
        ASSERT_TRUE(created) << created.error().message;
        engine = std::move(*created);
    }
    static void TearDownTestSuite() { engine.reset(); }

    static std::unique_ptr<Layout> lay(std::string_view text, const Options &options = {},
                                       const Style &style = {}, std::span<const Span> spans = {}) {
        return engine->layout(text, style, options, spans);
    }
    static std::unique_ptr<Layout> wrapped(std::string_view text, float width,
                                           Wrap wrap = Wrap::word, int max_lines = 0) {
        return lay(text, {.max_width = width, .max_lines = max_lines, .wrap = wrap});
    }
    static TestCanvas drawn(Layout &layout) {
        TestCanvas canvas(static_cast<int>(std::ceil(layout.width())) + 20,
                          static_cast<int>(std::ceil(layout.height())) + 20);
        layout.draw(canvas, {10, 10}, white);
        return canvas;
    }
    static float line_height(const Layout &layout) {
        return layout.height() / static_cast<float>(layout.lines());
    }
    // Where each line starts in the text.
    static std::vector<std::size_t> starts(const Layout &layout) {
        std::vector<std::size_t> result;
        for (int i = 0; i < layout.lines(); ++i) {
            const auto offset =
                layout.offset_at({0, line_height(layout) * (static_cast<float>(i) + 0.5F)});
            result.push_back(layout.moved(offset, Move::line_start));
        }
        return result;
    }
    // Moves until nothing changes, and returns every place on the way.
    static std::vector<std::size_t> walk(const Layout &layout, std::size_t from, Move move) {
        std::vector<std::size_t> result{from};
        while (result.size() < 1000) {
            const auto next = layout.moved(result.back(), move);
            if (next == result.back())
                break;
            result.push_back(next);
        }
        return result;
    }

    static std::unique_ptr<Engine> engine;
};
std::unique_ptr<Engine> LayoutTest::engine;

TEST_F(LayoutTest, EmptyTextHasALine) {
    const auto empty = lay("");
    EXPECT_EQ(empty->lines(), 1);
    EXPECT_EQ(empty->width(), 0);
    EXPECT_EQ(empty->height(), lay("x")->height());
    EXPECT_EQ(empty->baseline(), lay("x")->baseline());
    EXPECT_FALSE(empty->shortened());
    EXPECT_EQ(empty->caret(0), (paint::Rect{0, 0, 0, empty->height()}));
    EXPECT_EQ(empty->offset_at({5, 5}), 0U);
    EXPECT_TRUE(empty->selection(0, 10).empty());
    for (const auto move : {Move::left, Move::right, Move::up, Move::down, Move::word_left,
                            Move::word_right, Move::line_start, Move::line_end})
        EXPECT_EQ(empty->moved(0, move), 0U);
    EXPECT_TRUE(drawn(*empty).drawn.empty());
}

TEST_F(LayoutTest, SizeFollowsTheText) {
    EXPECT_GT(lay("wide text")->width(), lay("wide")->width());
    EXPECT_NEAR(lay("wide text", {}, {.size = 26})->width(), 2 * lay("wide text")->width(), 0.5F);
    EXPECT_GT(lay("x", {}, {.size = 26})->height(), lay("x")->height());
    EXPECT_GT(lay("bold text", {}, {.weight = 700})->width(), lay("bold text")->width());
}

TEST_F(LayoutTest, NewlinesOfEveryKind) {
    EXPECT_EQ(lay("a\nb")->lines(), 2);
    EXPECT_EQ(lay("a\r\nb")->lines(), 2);
    EXPECT_EQ(lay("a\rb")->lines(), 2);
    EXPECT_EQ(lay("a\u2028b\u2029c\u0085d")->lines(), 4);
    EXPECT_EQ(lay("a\n")->lines(), 2);
    EXPECT_EQ(lay("\n\n")->lines(), 3);
    const auto two = lay("a\nlonger");
    EXPECT_EQ(two->width(), lay("longer")->width());
    EXPECT_EQ(two->caret(2).y, two->height() / 2);
    EXPECT_EQ(two->caret(1).y, 0);
}

TEST_F(LayoutTest, WrapsBetweenWords) {
    const std::string text = "one two three four five six seven eight nine ten";
    const auto layout = wrapped(text, 80);
    EXPECT_GT(layout->lines(), 3);
    EXPECT_LE(layout->width(), 80);
    for (const auto start : starts(*layout)) {
        EXPECT_NE(text[start], ' ');
        if (start > 0) {
            EXPECT_EQ(text[start - 1], ' ') << start;
        }
    }
}

TEST_F(LayoutTest, BreaksWordsThatAreTooLong) {
    const std::string text = "a pneumonoultramicroscopicsilicovolcanoconiosis";
    const auto layout = wrapped(text, 60);
    EXPECT_GT(layout->lines(), 3);
    EXPECT_LE(layout->width(), 60);
    EXPECT_EQ(starts(*layout)[1], 2U) << "the long word starts on its own line";
    EXPECT_LT(starts(*wrapped(text, 60, Wrap::anywhere))[1], text.size());
    EXPECT_GT(starts(*wrapped(text, 60, Wrap::anywhere))[1], 2U);
}

TEST_F(LayoutTest, WrapsWithoutSpaces) {
    for (const std::string_view text : {"ภาษาไทยไม่มีการเว้นวรรคระหว่างคำจึงต้องตัดคำด้วยพจนานุกรม",
                                        "漢字かな交じり文は、行の途中で折り返すことができます。",
                                        "ພາສາລາວບໍ່ມີການຍະຫວ່າງ", "ភាសាខ្មែរមិនមានចន្លោះរវាងពាក្យទេ"}) {
        const auto layout = wrapped(text, 70);
        EXPECT_GT(layout->lines(), 1) << text;
        EXPECT_LE(layout->width(), 70.1F) << text;
    }
}

TEST_F(LayoutTest, SpacesAtTheEndOfALineTakeNoRoom) {
    const float width = lay("aaaa bbbb")->width() - 1;
    const auto layout = wrapped("aaaa          bbbb", width);
    EXPECT_EQ(layout->lines(), 2);
    EXPECT_EQ(layout->width(), lay("bbbb")->width());
    EXPECT_EQ(lay("aaaa  ")->width(),
              lay("aaaa")->width() + 2 * (lay("a a")->width() - lay("aa")->width()))
        << "but at the end of the text they do, for text entry";
}

TEST_F(LayoutTest, SpaceAfterTheLastWordNeedNotFit) {
    const auto layout = wrapped("aaaa bbbb cccc", lay("aaaa bbbb")->width());
    EXPECT_EQ(starts(*layout), (std::vector<std::size_t>{0, 10}));
}

TEST_F(LayoutTest, TabsSeparateRightToLeftParts) {
    // The paragraph runs from left to right, so the part after the tab is on the right.
    const std::string text = "a שלום\tעולם";
    const auto layout = lay(text);
    EXPECT_GT(layout->caret(text.size() - 2).x, layout->caret(4).x);
}

TEST_F(LayoutTest, GlyphsOfFallbackFontsFitIntoTheirLine) {
    for (const std::string_view text :
         {"མཁྱེན་བརྩེ", "ក្រុង ខ្មែរ", "မြန်မာဘာသာ", "ภาษาไทย ที่ นี้", "السلام عليكم", "हिन्दी र्क"}) {
        const auto layout = lay(text, {}, {.size = 30});
        for (const auto &glyph : drawn(*layout).drawn) {
            EXPECT_GE(glyph.y, 10 - 1) << text;
            EXPECT_LE(static_cast<float>(glyph.y + glyph.height), 10 + layout->height() + 1)
                << text;
        }
    }
}

TEST_F(LayoutTest, TallFallbackFontsMakeTheLineHigher) {
    const std::string_view tall = "ཧཱུྃ"; // Tibetan, with signs above and below
    if (drawn(*lay(tall, {}, {.size = 30})).drawn.empty())
        GTEST_SKIP() << "no Tibetan font";
    // A font with low lines
    const Style style{.family = "DejaVu Sans", .size = 30};
    const auto low = lay("x", {}, style), high = lay(tall, {}, style);
    EXPECT_GE(high->baseline(), low->baseline());
    EXPECT_GT(high->height(), low->height());
    for (const auto &glyph : drawn(*high).drawn)
        EXPECT_GE(glyph.y, 10 - 1);
}

TEST_F(LayoutTest, JoinedLettersAreNotCut) {
    // Each pair of letters is one glyph, 4 bytes long.
    const std::string text = "لالالالالالا";
    if (lay("لا")->width() >= lay("ل")->width() + lay("ا")->width())
        GTEST_SKIP() << "the Arabic font does not join them";
    for (int width = 8; width < 60; ++width)
        for (const auto start : starts(*wrapped(text, static_cast<float>(width), Wrap::anywhere)))
            EXPECT_EQ(start % 4, 0U) << width;
}

TEST_F(LayoutTest, CaretGoesInsideJoinedLetters) {
    const auto layout = lay("لا");
    EXPECT_LT(layout->caret(2).x, layout->caret(0).x);
    EXPECT_GT(layout->caret(2).x, layout->caret(4).x);
}

TEST_F(LayoutTest, RightToLeftTextThatIsTooWideShowsItsBeginning) {
    const Style large{.size = 40};
    for (const auto align : {Align::start, Align::center, Align::end, Align::left, Align::right}) {
        const Options options{.max_width = 5, .wrap = Wrap::anywhere, .align = align};
        EXPECT_NEAR(lay("ש", options, large)->caret(0).x, 5, 0.01F);
        EXPECT_NEAR(lay("m", options, large)->caret(0).x, 0, 0.01F);
    }
}

TEST_F(LayoutTest, HiddenParagraphsPutTheEllipsisAtTheEnd) {
    const auto first = lay("aaaa bbbb");
    for (const auto place : {Shorten::start, Shorten::middle, Shorten::end}) {
        const auto layout = lay("aaaa bbbb\ncccc", {.max_width = first->width() + 30,
                                                    .max_lines = 1,
                                                    .wrap = Wrap::word,
                                                    .shorten = place});
        EXPECT_TRUE(layout->shortened());
        EXPECT_FLOAT_EQ(layout->caret(4).x, first->caret(4).x) << "the beginning is shown";
    }
}

TEST_F(LayoutTest, TheLastLineIsShortenedWhereAsked) {
    const std::string text = "aaaa bbbb cccc dddd eeee ffff gggg hhhh";
    const auto layout = lay(
        text, {.max_width = 100, .max_lines = 1, .wrap = Wrap::word, .shorten = Shorten::start});
    EXPECT_TRUE(layout->shortened());
    EXPECT_FLOAT_EQ(layout->caret(1).x, layout->caret(4).x) << "hidden behind the ellipsis";
    EXPECT_LT(layout->caret(text.size() - 4).x, layout->caret(text.size()).x) << "shown";
}

TEST_F(LayoutTest, EllipsisFollowsTheTextAroundIt) {
    // The paragraph runs from left to right, but the cut is inside the Hebrew part.
    std::string text = "a ";
    for (int i = 0; i < 30; ++i)
        text += "ש";
    text += " b";
    const auto layout = lay(text, {.max_width = 150, .shorten = Shorten::middle});
    ASSERT_TRUE(layout->shortened());
    EXPECT_GT(layout->caret(6).x, layout->caret(text.size() - 6).x)
        << "the Hebrew before the cut is right of the Hebrew after it";
}

TEST_F(LayoutTest, ExactWidthFits) {
    for (const std::string_view text : {"Hello World", "مرحبا بالعالم", "漢字"}) {
        const float width = lay(text)->width();
        EXPECT_FALSE(lay(text, {.max_width = width})->shortened()) << text;
        EXPECT_EQ(wrapped(text, width)->lines(), 1) << text;
        EXPECT_TRUE(lay(text, {.max_width = width - 1})->shortened()) << text;
    }
}

TEST_F(LayoutTest, ShortensAtEachPlace) {
    const std::string text = "abcdefghijklmnopqrstuvwxyz";
    for (const auto place : {Shorten::end, Shorten::middle, Shorten::start}) {
        const auto layout = lay(text, {.max_width = 100, .shorten = place});
        EXPECT_TRUE(layout->shortened());
        EXPECT_EQ(layout->lines(), 1);
        EXPECT_LE(layout->width(), 100.1F);
        EXPECT_GT(layout->width(), 80);
        // The caret can only stand next to visible characters.
        const auto places = walk(*layout, 0, Move::right);
        EXPECT_EQ(places.front(), 0U);
        EXPECT_EQ(places.back(), text.size());
        EXPECT_LT(places.size(), 20U);
        const std::set<std::size_t> visible(places.begin(), places.end());
        EXPECT_EQ(visible.contains(2), place != Shorten::start);
        EXPECT_EQ(visible.contains(24), place != Shorten::end);
    }
    const auto uncut = lay(text, {.max_width = 100, .shorten = Shorten::none});
    EXPECT_FALSE(uncut->shortened());
    EXPECT_EQ(uncut->width(), lay(text)->width());
}

TEST_F(LayoutTest, ShorteningKeepsCharactersWhole) {
    std::string text;
    for (int i = 0; i < 6; ++i)
        text += family_emoji;
    const auto all = static_cast<int>(lay(text)->width());
    for (int most = 1; most < all; most += 3) {
        const auto width = static_cast<float>(most);
        const auto layout = lay(text, {.max_width = width});
        EXPECT_LE(layout->width(), width + 0.1F);
        for (const auto offset : walk(*layout, 0, Move::right))
            EXPECT_EQ(offset % family_emoji.size(), 0U);
    }
    // Letters with marks, written as two characters.
    const auto accents =
        lay("e\u0301e\u0301e\u0301e\u0301e\u0301e\u0301e\u0301e\u0301", {.max_width = 40});
    for (const auto offset : walk(*accents, 0, Move::right))
        EXPECT_EQ(offset % 3, 0U);
}

TEST_F(LayoutTest, NothingIsDrawnWithoutRoomForTheEllipsis) {
    const auto layout = lay("some text", {.max_width = 2});
    EXPECT_TRUE(layout->shortened());
    EXPECT_EQ(layout->width(), 0);
    EXPECT_GT(layout->height(), 0);
    EXPECT_TRUE(drawn(*layout).drawn.empty());
    EXPECT_EQ(lay("some text", {.max_width = -5})->width(), 0);
}

TEST_F(LayoutTest, AnyTextCanStandForTheRest) {
    const std::string text = "one two three four five";
    const auto usual = lay(text, {.max_width = 80});
    const auto longer = lay(text, {.max_width = 80, .ellipsis = " [more]"});
    EXPECT_TRUE(longer->shortened());
    EXPECT_LE(longer->width(), 80.1F);
    // Where the first character that is not shown would begin.
    const auto shown = [](const Layout &layout) { return walk(layout, 0, Move::right).size(); };
    EXPECT_LT(shown(*longer), shown(*usual));
    const auto nothing = lay(text, {.max_width = 80, .ellipsis = ""});
    EXPECT_TRUE(nothing->shortened());
    EXPECT_GE(shown(*nothing), shown(*usual));
    EXPECT_LE(nothing->width(), 80.1F);
    EXPECT_GT(nothing->width(), 40);
    // The font of the tests does not have this one, and nobody needs so many.
    EXPECT_EQ(lay(text, {.max_width = 80, .ellipsis = "\U0010fffd"})->width(),
              lay(text, {.max_width = 80, .ellipsis = "..."})->width());
    EXPECT_EQ(lay(text, {.max_width = 200, .ellipsis = std::string(17, 'i')})->width(),
              lay(text, {.max_width = 200, .ellipsis = std::string(16, 'i')})->width());
    EXPECT_GT(lay(text, {.max_width = 80, .ellipsis = "\xff"})->width(), 0);
}

TEST_F(LayoutTest, MostLines) {
    const std::string text = "one two three four five six seven eight nine ten";
    const auto layout = wrapped(text, 80, Wrap::word, 2);
    EXPECT_EQ(layout->lines(), 2);
    EXPECT_TRUE(layout->shortened());
    EXPECT_LE(layout->width(), 80.1F);
    EXPECT_FALSE(wrapped(text, 80, Wrap::word, 20)->shortened());

    const auto paragraphs = lay("first\nsecond\nthird", {.max_lines = 2});
    EXPECT_EQ(paragraphs->lines(), 2);
    EXPECT_TRUE(paragraphs->shortened());
    EXPECT_GT(paragraphs->width(), lay("second")->width()) << "an ellipsis shows that more follows";
    const auto cut = lay("first\nsecond", {.max_lines = 1, .shorten = Shorten::none});
    EXPECT_TRUE(cut->shortened());
    EXPECT_EQ(cut->width(), lay("first")->width());
}

TEST_F(LayoutTest, ShortensRightToLeftTextOnTheLeft) {
    const std::string text = "שלום עולם שלום עולם שלום עולם";
    const auto layout = lay(text, {.max_width = 60});
    EXPECT_TRUE(layout->shortened());
    // The text starts at the right edge, and the ellipsis is left of it.
    EXPECT_NEAR(layout->caret(0).x, 60, 0.1F);
    const auto last = walk(*layout, 0, Move::left);
    EXPECT_GT(last.size(), 4U);
    EXPECT_LT(layout->caret(last[last.size() - 2]).x, 25);
}

TEST_F(LayoutTest, Aligns) {
    const auto start = [](std::string_view text, Align align) {
        return lay(text, {.max_width = 200, .align = align})->caret(0).x;
    };
    const float latin = lay("abc")->width(), hebrew = lay("שלום")->width();
    EXPECT_EQ(start("abc", Align::start), 0);
    EXPECT_EQ(start("abc", Align::left), 0);
    EXPECT_FLOAT_EQ(start("abc", Align::end), 200 - latin);
    EXPECT_FLOAT_EQ(start("abc", Align::right), 200 - latin);
    EXPECT_FLOAT_EQ(start("abc", Align::center), (200 - latin) / 2);
    EXPECT_FLOAT_EQ(start("שלום", Align::start), 200);
    EXPECT_FLOAT_EQ(start("שלום", Align::end), hebrew);
    EXPECT_FLOAT_EQ(start("שלום", Align::left), hebrew);
    const auto lines = lay("a\nlonger", {.align = Align::right});
    EXPECT_FLOAT_EQ(lines->caret(1).x, lines->width()) << "without a limit, within the widest line";
}

TEST_F(LayoutTest, LineHeight) {
    const auto text = lay("a\nb", {.line_height = 2}, {.size = 20});
    EXPECT_EQ(text->height(), 80);
    EXPECT_EQ(text->caret(2).y, 40);
    const auto one = lay("a", {.line_height = 1}, {.size = 20});
    EXPECT_EQ(one->height(), 20);
    EXPECT_GT(one->baseline(), 10);
    EXPECT_LT(one->baseline(), 20);
}

TEST_F(LayoutTest, HeightStaysTheSameWithOtherScripts) {
    const float height = lay("Title")->height();
    for (const std::string_view text :
         {"Title 漢字", "Title 한국어", "Title \U0001F600", "Title ❤"})
        EXPECT_NEAR(lay(text)->height(), height, 1) << text;
}

TEST_F(LayoutTest, LetterSpacing) {
    const Style wide{.letter_spacing = 3};
    EXPECT_FLOAT_EQ(lay("abcd", {}, wide)->width(), lay("a")->width() + lay("b")->width() +
                                                        lay("c")->width() + lay("d")->width() + 9);
    EXPECT_FLOAT_EQ(lay("abcd")->width(), lay("abcd", {}, wide)->width() - 9);
    EXPECT_NEAR(lay("سلام", {}, wide)->width(), lay("سلام")->width(), 0.01F)
        << "joined letters stay together";
    EXPECT_EQ(lay("", {}, wide)->width(), 0);
    EXPECT_GE(lay("abc", {}, {.letter_spacing = -100})->width(), 0);
    // A ligature would swallow the space between its letters.
    for (const char *family : {"sans-serif", "DejaVu Sans"})
        EXPECT_EQ(drawn(*lay("ffi", {}, {.family = family, .letter_spacing = 3})).drawn.size(), 3U);
    const std::vector<Span> spans{{.begin = 2, .end = 4, .style = wide}};
    EXPECT_FLOAT_EQ(lay("abcd", {}, {}, spans)->width(), lay("abcd")->width() + 3)
        << "the last letter gets no space";
}

TEST_F(LayoutTest, Tabs) {
    const float space = lay("a a")->width() - lay("aa")->width();
    const auto layout = lay("a\tb\tc");
    EXPECT_NEAR(layout->caret(2).x, 8 * space, 0.1F);
    EXPECT_NEAR(layout->caret(4).x, 16 * space, 0.1F);
    EXPECT_NEAR(lay("\t\t")->width(), 16 * space, 0.1F);
    EXPECT_NEAR(lay("a\tb", {.tab_width = 4})->caret(2).x, 4 * space, 0.1F);
    EXPECT_NEAR(lay("\t", {.tab_width = 0})->width(), 0, 0.1F);
    EXPECT_NEAR(lay("\t", {.tab_width = std::numeric_limits<float>::infinity()})->width(),
                8 * space, 0.1F);
    EXPECT_LE(lay("a\tb\tc\td", {.max_width = 100, .shorten = Shorten::middle})->width(), 100.1F);
}

TEST_F(LayoutTest, SpansChangeColorAndStyle) {
    const std::string text = "plain colored bold";
    const std::vector<Span> spans{{.begin = 6, .end = 13, .color = red, .has_color = true},
                                  {.begin = 14, .end = 18, .style = {.weight = 700}}};
    const auto layout = lay(text, {}, {}, spans);
    EXPECT_GT(layout->width(), lay(text)->width());
    const auto canvas = drawn(*layout);
    ASSERT_EQ(canvas.drawn.size(), 16U);
    for (std::size_t i = 0; i < canvas.drawn.size(); ++i)
        EXPECT_EQ(canvas.drawn[i].color, i >= 5 && i < 12 ? red : white) << i;

    const auto larger =
        lay(text, {}, {}, std::vector<Span>{{.begin = 0, .end = 5, .style = {.size = 40}}});
    EXPECT_GT(larger->height(), 2 * layout->height());
}

TEST_F(LayoutTest, SpansHaveBackgrounds) {
    const std::vector<Span> spans{
        {.begin = 2, .end = 5, .style = {.size = 20}, .background = red},
        {.begin = 5, .end = 7, .background = {0, 0, 255, 255}},
    };
    const auto layout = lay("a bcdef g", {}, {}, spans);
    const auto canvas = drawn(*layout);
    ASSERT_EQ(canvas.boxes.size(), 2U);
    const auto &large = canvas.boxes[0], &small = canvas.boxes[1];
    EXPECT_EQ(large.color, red);
    EXPECT_EQ(large.rect.x, std::round(10 + layout->caret(2).x));
    EXPECT_EQ(small.rect.x, large.rect.x + large.rect.width) << "nothing between them";
    EXPECT_EQ(small.rect.x + small.rect.width, std::round(10 + layout->caret(7).x));
    // As high as their own letters, on the same baseline.
    EXPECT_GT(large.rect.height, small.rect.height);
    EXPECT_LE(large.rect.height, layout->height());
    EXPECT_GT(small.rect.y, large.rect.y);
    EXPECT_LT(small.rect.y + small.rect.height, large.rect.y + large.rect.height);
    EXPECT_TRUE(drawn(*lay("a bcdef g")).boxes.empty());

    // One for each line, as wide as what is there, also with an ellipsis.
    const std::string text = "one two three four";
    const std::vector<Span> all{{.begin = 0, .end = text.size(), .background = red}};
    const auto lines = lay(text, {.max_width = 60, .max_lines = 2, .wrap = Wrap::word}, {}, all);
    ASSERT_EQ(lines->lines(), 2);
    ASSERT_TRUE(lines->shortened());
    const auto on_lines = drawn(*lines);
    ASSERT_EQ(on_lines.boxes.size(), 2U);
    float widest = 0;
    for (const auto &box : on_lines.boxes) {
        EXPECT_EQ(box.rect.x, 10);
        widest = std::max(widest, box.rect.width);
    }
    EXPECT_NEAR(widest, lines->width(), 1);
    EXPECT_GE(on_lines.boxes[1].rect.y, on_lines.boxes[0].rect.y + on_lines.boxes[0].rect.height);
}

TEST_F(LayoutTest, FindsTheSpanAtAPoint) {
    // The second one is overwritten in part by the third.
    const std::string text = "ab cd שלום xy";
    const std::vector<Span> spans{{.begin = 100, .end = 200},
                                  {.begin = 3, .end = 14, .style = {.weight = 700}},
                                  {.begin = 6, .end = 14, .color = red, .has_color = true}};
    const auto layout = lay(text, {}, {}, spans);
    const float middle = layout->height() / 2;
    const auto at = [&](std::size_t begin, std::size_t end) {
        const auto parts = layout->selection(begin, end);
        return layout->span_at({parts.at(0).x + parts.at(0).width / 2, middle});
    };
    EXPECT_EQ(at(0, 1), -1);
    EXPECT_EQ(at(3, 4), 1);
    EXPECT_EQ(at(6, 8), 2) << "the first letter of a word that runs to the left";
    EXPECT_EQ(at(12, 14), 2);
    EXPECT_EQ(at(15, 16), -1);
    EXPECT_EQ(layout->span_at({layout->caret(3).x + 1, -1}), -1);
    EXPECT_EQ(layout->span_at({layout->caret(3).x + 1, layout->height()}), -1);
    EXPECT_EQ(layout->span_at({-1, middle}), -1);
    EXPECT_EQ(layout->span_at({layout->width() + 1, middle}), -1);
    EXPECT_EQ(lay(text)->span_at({1, middle}), -1);

    // Both halves of a part that goes on in the next line.
    const std::vector<Span> link{{.begin = 4, .end = 13}};
    const auto lines = lay("one two three four", {.max_width = 60, .wrap = Wrap::word}, {}, link);
    ASSERT_GE(lines->lines(), 2);
    const auto parts = lines->selection(4, 13);
    ASSERT_GE(parts.size(), 2U);
    for (const auto &part : parts)
        EXPECT_EQ(lines->span_at({part.x + part.width / 2, part.y + part.height / 2}), 0);
    EXPECT_EQ(lines->span_at({1, 1}), -1);

    // The ellipsis belongs to what is cut off.
    const std::vector<Span> end{{.begin = 4, .end = 18}};
    const auto cut = lay("one two three four", {.max_width = 60}, {}, end);
    ASSERT_TRUE(cut->shortened());
    EXPECT_EQ(cut->span_at({cut->width() - 1, middle}), 0);
}

TEST_F(LayoutTest, BrokenSpansDoNoHarm) {
    const std::vector<Span> spans{{.begin = 5, .end = 2, .color = red, .has_color = true},
                                  {.begin = 100, .end = 200, .color = red, .has_color = true},
                                  {.begin = 1, .end = 2, .color = red, .has_color = true}};
    const auto layout = lay("äöü", {}, {}, spans);
    EXPECT_EQ(layout->width(), lay("äöü")->width());
    drawn(*layout);
}

TEST_F(LayoutTest, ColorsDoNotDisturbJoinedLetters) {
    const std::string text = "سلام";
    const std::vector<Span> spans{{.begin = 2, .end = 4, .color = red, .has_color = true}};
    const auto plain = lay(text), colored = lay(text, {}, {}, spans);
    EXPECT_EQ(colored->width(), plain->width());
    const auto a = drawn(*plain), b = drawn(*colored);
    ASSERT_EQ(a.drawn.size(), b.drawn.size());
    for (std::size_t i = 0; i < a.drawn.size(); ++i)
        EXPECT_EQ(a.drawn[i].id, b.drawn[i].id);

    // Another weight needs another font, but the letters still join.
    const std::vector<Span> bold{{.begin = 2, .end = 4, .style = {.weight = 700}}};
    const std::vector<Span> alone{{.begin = 2, .end = 4, .style = {.weight = 700}}};
    const float joined = lay(text, {}, {}, bold)->width();
    const float separate =
        lay("س")->width() + lay("ل", {}, {.weight = 700})->width() + lay("ام")->width();
    EXPECT_NE(joined, separate);
}

TEST_F(LayoutTest, UnderlineAndStrikethrough) {
    const auto layout =
        lay("Hello مرحبا", {}, {.size = 26, .underline = true, .strikethrough = true});
    const auto canvas = drawn(*layout);
    ASSERT_EQ(canvas.boxes.size(), 2U) << "one line, although there are two fonts";
    const float baseline = 10 + layout->baseline();
    const auto &under = canvas.boxes[0].rect, &through = canvas.boxes[1].rect;
    EXPECT_FLOAT_EQ(under.width, layout->width());
    EXPECT_GT(under.y, baseline);
    EXPECT_LE(under.y + under.height, 10 + layout->height());
    EXPECT_LT(through.y, baseline);
    EXPECT_GT(through.y, baseline - 20);
    EXPECT_EQ(under.y, std::round(under.y));
    EXPECT_EQ(under.height, std::round(under.height));
}

TEST_F(LayoutTest, CaretWalksThroughLatinText) {
    const auto layout = lay("Hello");
    float last = -1;
    for (std::size_t i = 0; i <= 5; ++i) {
        const auto caret = layout->caret(i);
        EXPECT_GT(caret.x, last);
        EXPECT_EQ(caret.height, layout->height());
        EXPECT_EQ(layout->offset_at({caret.x, 5}), i);
        last = caret.x;
    }
    EXPECT_FLOAT_EQ(last, layout->width());
    EXPECT_EQ(layout->caret(100).x, last);
    EXPECT_EQ(layout->offset_at({-100, -100}), 0U);
    EXPECT_EQ(layout->offset_at({1000, 1000}), 5U);
}

TEST_F(LayoutTest, CaretWalksThroughHebrewText) {
    const auto layout = lay("שלום");
    EXPECT_FLOAT_EQ(layout->caret(0).x, layout->width());
    EXPECT_FLOAT_EQ(layout->caret(8).x, 0);
    EXPECT_EQ(layout->moved(0, Move::left), 2U);
    EXPECT_EQ(layout->moved(2, Move::right), 0U);
    EXPECT_EQ(layout->moved(0, Move::word_left), 8U);
}

TEST_F(LayoutTest, CaretVisitsEveryPlaceInMixedText) {
    for (const std::string_view text :
         {"abc שלום def", "שלום abc עולם", "abc שלום 123 עולם def", "שלום", "(שלום) abc",
          "abc שלום", "שלום abc 12 עולם 34", "‮abc‬ def", "سلام ABC مرحبا"}) {
        const auto layout = lay(text);
        const bool from_right = layout->caret(0).x > layout->caret(text.size()).x;
        const auto places = walk(*layout, 0, from_right ? Move::left : Move::right);
        std::set<std::size_t> all;
        for (std::size_t i = 0; i <= text.size(); ++i)
            if (i == text.size() || (static_cast<unsigned char>(text[i]) & 0xc0) != 0x80)
                all.insert(i);
        const std::set<std::size_t> visited(places.begin(), places.end());
        EXPECT_EQ(visited, all) << text;
        EXPECT_EQ(places.size(), all.size()) << text;
        EXPECT_EQ(places.back(), text.size()) << text;
        // It always moves in the direction of the key, and back the same way.
        for (std::size_t i = 1; i < places.size(); ++i) {
            const float before = layout->caret(places[i - 1]).x, after = layout->caret(places[i]).x;
            EXPECT_TRUE(from_right ? after <= before : after >= before) << text << " " << i;
            EXPECT_EQ(layout->moved(places[i], from_right ? Move::right : Move::left),
                      places[i - 1])
                << text;
        }
    }
}

TEST_F(LayoutTest, CaretStaysOutsideOfCharactersWithSeveralParts) {
    const std::string text = "a" + std::string(family_emoji) + "e\u0301b";
    const std::vector<std::size_t> expected{0, 1, 1 + family_emoji.size(), text.size() - 1,
                                            text.size()};
    EXPECT_EQ(walk(*lay(text), 0, Move::right), expected);
    EXPECT_EQ(lay(text)->caret(3), lay(text)->caret(1));
}

TEST_F(LayoutTest, CaretMovesByWords) {
    const auto layout = lay("one, two-three  four");
    EXPECT_EQ(walk(*layout, 0, Move::word_right), (std::vector<std::size_t>{0, 3, 8, 14, 20}));
    EXPECT_EQ(walk(*layout, 20, Move::word_left), (std::vector<std::size_t>{20, 16, 9, 5, 0}));
}

TEST_F(LayoutTest, CaretMovesBetweenLines) {
    const std::string text = "first line\nsecond line\nthird";
    const auto layout = lay(text);
    EXPECT_EQ(layout->moved(3, Move::line_end), 10U);
    EXPECT_EQ(layout->moved(15, Move::line_start), 11U);
    EXPECT_EQ(layout->moved(10, Move::right), 11U);
    EXPECT_EQ(layout->moved(11, Move::left), 10U);
    EXPECT_EQ(layout->moved(0, Move::down), 11U);
    EXPECT_EQ(layout->moved(11, Move::up), 0U);
    EXPECT_EQ(layout->moved(3, Move::up), 0U);
    EXPECT_EQ(layout->moved(25, Move::down), text.size());

    const auto soft = wrapped("one two three four five six", 60);
    ASSERT_GT(soft->lines(), 2);
    const auto second = starts(*soft)[1];
    const auto end = soft->moved(0, Move::line_end);
    EXPECT_EQ(end, second - 1) << "before the space at which the line was broken";
    EXPECT_EQ(soft->caret(end).y, 0);
    EXPECT_EQ(soft->moved(end, Move::right), second);
    EXPECT_EQ(soft->moved(second, Move::left), end);
}

TEST_F(LayoutTest, Selection) {
    const auto layout = lay("Hello World");
    const auto part = layout->selection(2, 7);
    ASSERT_EQ(part.size(), 1U);
    EXPECT_FLOAT_EQ(part[0].x, layout->caret(2).x);
    EXPECT_NEAR(part[0].x + part[0].width, layout->caret(7).x, 0.01F);
    EXPECT_TRUE(layout->selection(3, 3).empty());
    EXPECT_TRUE(layout->selection(7, 2).empty());
    ASSERT_EQ(layout->selection(0, 1000).size(), 1U);
    EXPECT_FLOAT_EQ(layout->selection(0, 1000)[0].width, layout->width());
    EXPECT_EQ(lay("a\nb\nc")->selection(0, 5).size(), 3U);

    // From inside the English part into the Hebrew part: two pieces.
    const auto mixed = lay("abc שלום def");
    EXPECT_EQ(mixed->selection(1, 6).size(), 2U);
    EXPECT_EQ(mixed->selection(0, 17).size(), 1U);
}

TEST_F(LayoutTest, BrokenTextShowsReplacementCharacters) {
    const auto broken = lay("a\xff\xc3(b");
    EXPECT_EQ(broken->width(), lay("a\uFFFD\uFFFD(b")->width());
    EXPECT_EQ(walk(*broken, 0, Move::right), (std::vector<std::size_t>{0, 1, 2, 3, 4, 5}));
    EXPECT_EQ(lay(std::string("a\0b\x01", 4))->width(), lay("ab")->width());
}

TEST_F(LayoutTest, LongTextIsCut) {
    const std::string text(1 << 20, 'x');
    const auto layout = lay(text, {.max_width = 100});
    EXPECT_TRUE(layout->shortened());
    EXPECT_LE(layout->width(), 100.1F);
}

TEST_F(LayoutTest, DrawsTheSameAfterCachesWereDropped) {
    const auto layout = lay("Clock 10:31 שלום \U0001F600");
    const auto first = drawn(*layout), again = drawn(*layout);
    ASSERT_FALSE(first.drawn.empty());
    for (std::size_t i = 0; i < first.drawn.size(); ++i)
        EXPECT_EQ(first.drawn[i].id, again.drawn[i].id) << "a GPU can keep its copy";
    engine->shrink();
    engine->shrink();
    engine->shrink();
    EXPECT_EQ(drawn(*layout).pixels, first.pixels);
    engine->fonts_changed();
    EXPECT_EQ(drawn(*layout).pixels, first.pixels);
    EXPECT_EQ(drawn(*lay("Clock 10:31 שלום \U0001F600")).pixels, first.pixels);
}

TEST_F(LayoutTest, DrawsOnlyWhatCanBeSeen) {
    std::string text;
    for (int i = 0; i < 400; ++i)
        text += "Words, שלום 漢字 😀 z̀́̂̃̄̅̆̇ ";
    const std::vector<Span> spans{{100, 4000, {.size = 20, .underline = true}, red, true}};
    struct Case {
        std::unique_ptr<Layout> layout;
        paint::Point place;
    };
    std::array cases{
        Case{lay(text, {.max_width = 300, .wrap = Wrap::word}, {}, spans), {5, -2000}},
        Case{lay(text, {}, {}, spans), {-9000, 20}},
    };
    for (auto &[layout, place] : cases) {
        TestCanvas all(320, 200), part(320, 200);
        part.seen = {100, 60, 90, 40};
        layout->draw(all, place, white);
        layout->draw(part, place, white);
        ASSERT_FALSE(part.drawn.empty());
        EXPECT_LT(part.drawn.size(), all.drawn.size() / 4);
        for (int y = part.seen.y; y < part.seen.y + part.seen.height; ++y)
            for (int x = part.seen.x; x < part.seen.x + part.seen.width; ++x) {
                const auto at = static_cast<std::size_t>(y * 320 + x);
                ASSERT_EQ(part.pixels[at], all.pixels[at]) << x << ' ' << y;
            }
    }
}

TEST_F(LayoutTest, UnderlinedTabsCanBeSeen) {
    const auto layout = lay("\t\t", {}, {.size = 40, .underline = true, .strikethrough = true});
    TestCanvas all(200, 80);
    layout->draw(all, {0, 0}, white);
    ASSERT_EQ(all.boxes.size(), 2U);
    for (const auto &box : all.boxes) {
        TestCanvas part(200, 80);
        part.seen = {0, static_cast<int>(box.rect.y), 200, 1};
        layout->draw(part, {0, 0}, white);
        EXPECT_EQ(part.boxes.size(), 2U) << "only its own row was drawn again";
    }
}

// Draws parts of a picture again, and compares it with one that was drawn at once.
TEST_F(LayoutTest, DrawingAPartLooksTheSame) {
    std::string text;
    for (int i = 0; i < 12; ++i)
        text += "fjWords\tשלום, 漢字 😀 z̀́̂̃̄̅̆̇ ﷽ किताब\n";
    std::minstd_rand random(5);
    const auto next = [&](int below) {
        return static_cast<int>(random() % static_cast<unsigned>(below));
    };
    constexpr int width = 500, height = 260;
    paint::Raster raster;
    for (const float scale : {1.0F, 1.25F, 3.7F})
        for (const float line_height : {0.0F, 0.01F, 0.6F, 2.0F})
            for (const bool italic : {false, true}) {
                const Style style{.size = 13 * scale,
                                  .weight = italic ? 700 : 400,
                                  .italic = italic,
                                  .underline = italic,
                                  .letter_spacing = italic ? -2 * scale : 0};
                const std::vector<Span> spans{
                    {20,
                     90,
                     {.family = "serif", .size = 31 * scale, .strikethrough = true},
                     red,
                     true}};
                const auto layout = lay(text,
                                        {.max_width = 360 * scale,
                                         .wrap = Wrap::word,
                                         .align = italic ? Align::right : Align::start,
                                         .line_height = line_height},
                                        style, spans);
                const auto draw = [&](std::vector<std::uint32_t> &pixels, paint::Point place,
                                      std::span<const paint::Area> damage) {
                    raster.begin({pixels.data(), width, height, width}, damage);
                    for (const auto &area : damage)
                        raster.clear(area, {20, 20, 40, 255});
                    layout->draw(raster, place, white);
                    raster.push_clip({40, 30, 300, 150}, {});
                    raster.push_opacity({40, 30, 300, 150}, 0.5F);
                    layout->draw(raster, {place.x + 7.3F, place.y - 9}, red);
                    raster.end();
                };
                for (int round = 0; round < 8; ++round) {
                    const paint::Point place{static_cast<float>(next(400)) / 4 - 60,
                                             30 - layout->height() * static_cast<float>(next(8)) /
                                                      8};
                    std::vector<std::uint32_t> all(std::size_t{width} * height), part;
                    const paint::Area everything{0, 0, width, height};
                    draw(all, place, {&everything, 1});
                    part = all;
                    std::vector<paint::Area> damage;
                    for (int i = next(3); i >= 0; --i) {
                        damage.push_back({next(width), next(height), 1 + next(120), 1 + next(40)});
                        const auto &area = damage.back();
                        for (int y = area.y; y < std::min(area.y + area.height, height); ++y)
                            for (int x = area.x; x < std::min(area.x + area.width, width); ++x)
                                part[static_cast<std::size_t>(y * width + x)] = 0xff00ff00;
                    }
                    draw(part, place, damage);
                    ASSERT_TRUE(part == all) << "scale " << scale << ", line height " << line_height
                                             << ", italic " << italic << ", round " << round;
                }
            }
}

TEST_F(LayoutTest, NothingHasANegativeWidth) {
    // The invisible character at the end of the first line belongs to the Bengali one
    // before it, but runs in the other direction.
    const std::string text = "\u062c\u09f7\u200c\"";
    const auto layout = lay(text, {.max_width = 1, .wrap = Wrap::anywhere}, {.letter_spacing = -1});
    ASSERT_EQ(layout->lines(), 3);
    float widest = 0;
    for (const auto &part : layout->selection(0, text.size()))
        widest = std::max(widest, part.x + part.width);
    EXPECT_LE(widest, layout->width() + 1) << "wider than the text and its spacing";
    const auto line = layout->selection(2, 8);
    ASSERT_EQ(line.size(), 1U) << "the invisible character has no part of its own";
}

TEST_F(LayoutTest, MovesByQuartersOfAPixel) {
    const auto layout = lay("l", {}, {.size = 20});
    std::set<std::vector<std::uint32_t>> pictures;
    for (const float x : {10.0F, 10.25F, 10.5F, 10.75F, 10.05F, 10.3F}) {
        TestCanvas canvas(40, 40);
        layout->draw(canvas, {x, 5}, white);
        pictures.insert(canvas.pixels);
    }
    EXPECT_EQ(pictures.size(), 4U);
    TestCanvas whole(40, 40), higher(40, 40);
    layout->draw(whole, {10, 5}, white);
    layout->draw(higher, {10, 5.4F}, white);
    EXPECT_EQ(whole.pixels, higher.pixels) << "lines start on whole pixels";
}

TEST_F(LayoutTest, StrangePlacesAreIgnored) {
    const auto layout = lay("text");
    TestCanvas canvas(10, 10);
    for (const float x : {NAN, INFINITY, -INFINITY, 1e30F, -1e30F}) {
        layout->draw(canvas, {x, 0}, white);
        layout->draw(canvas, {0, x}, white);
        layout->offset_at({x, x});
    }
    EXPECT_TRUE(canvas.drawn.empty());
}

TEST_F(LayoutTest, StrangeOptionsAreIgnored) {
    const float width = lay("text")->width();
    EXPECT_EQ(lay("text", {.max_width = NAN, .max_lines = -3, .line_height = NAN})->width(), width);
    EXPECT_EQ(lay("text", {.max_width = INFINITY, .wrap = Wrap::word})->width(), width);
    EXPECT_EQ(lay("text", {}, {.size = NAN})->width(), width);
    EXPECT_GT(lay("text", {}, {.size = 1e9F})->width(), width);
    EXPECT_GT(lay("text", {}, {.size = -5})->height(), 0);
    EXPECT_GT(lay("text", {}, {.family = "No Such Font", .weight = 5000})->width(), 0);
    EXPECT_GT(lay("text", {}, {.family = ""})->width(), 0);
}

TEST(EngineTest, LayoutsOutliveTheEngine) {
    auto engine = Engine::create();
    ASSERT_TRUE(engine);
    const auto layout = (*engine)->layout("still here", {}, {});
    engine->reset();
    TestCanvas canvas(100, 40);
    layout->draw(canvas, {0, 0}, white);
    EXPECT_FALSE(canvas.drawn.empty());
}

TEST(EngineTest, NoProcessIsLeftAfterDrawing) {
    auto engine = Engine::create();
    ASSERT_TRUE(engine);
    const auto layout = (*engine)->layout("漢字", {}, {});
    EXPECT_GE(waitpid(-1, nullptr, WNOHANG), 0) << "it answers questions about fonts";
    TestCanvas canvas(100, 40);
    layout->draw(canvas, {0, 0}, white);
    EXPECT_EQ(waitpid(-1, nullptr, WNOHANG), -1);
    EXPECT_EQ(errno, ECHILD);
}

} // namespace
