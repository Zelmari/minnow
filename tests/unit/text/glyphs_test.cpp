#include "test_canvas.hpp"
#include "text/glyphs.hpp"
#include "text/text.hpp"

#include <gtest/gtest.h>

#include <set>
#include <string>

namespace {

using namespace minnow;
using namespace minnow::text;

constexpr paint::Color red{255, 0, 0, 255};

std::uint32_t glyph_of(const Font &font, char32_t character) {
    hb_codepoint_t glyph = 0;
    hb_font_get_nominal_glyph(font.shaper(), character, &glyph);
    return glyph;
}

std::shared_ptr<const Font> test_font(const std::string &name, float size) {
    FontSource source;
    source.path = std::string(FONTS) + "/" + name;
    source.colored = true;
    auto file = FontFile::open(source);
    return file ? std::make_shared<const Font>(file, size) : nullptr;
}

class GlyphTest : public testing::Test {
  protected:
    void SetUp() override {
        font = book.primary(book.family("sans-serif", 400, false), 20);
        ASSERT_TRUE(font);
    }
    // The horizontal center of all the ink.
    static float center(const Glyph &glyph) {
        float sum = 0, weight = 0;
        for (int y = 0; y < glyph.image.height; ++y)
            for (int x = 0; x < glyph.image.width; ++x) {
                const auto ink = static_cast<float>(glyph.image.data[y * glyph.image.stride + x]);
                sum += ink * (static_cast<float>(x) + 0.5F);
                weight += ink;
            }
        return static_cast<float>(glyph.left) + sum / weight;
    }

    FontBook book;
    GlyphCache cache;
    std::shared_ptr<const Font> font;
};

TEST_F(GlyphTest, ShiftsByQuarters) {
    const auto glyph = glyph_of(*font, 'm');
    const float start = center(*cache.find(font, glyph, 0, red));
    for (unsigned quarter = 1; quarter < 4; ++quarter)
        EXPECT_NEAR(center(*cache.find(font, glyph, quarter, red)),
                    start + static_cast<float>(quarter) / 4, 0.03F);
}

TEST_F(GlyphTest, KeepsGlyphs) {
    const auto *first = cache.find(font, glyph_of(*font, 'a'), 0, red);
    EXPECT_FALSE(first->image.colored);
    EXPECT_NE(first->image.id, 0U);
    const auto *second = cache.find(font, glyph_of(*font, 'b'), 0, red);
    EXPECT_NE(first->image.id, second->image.id);
    EXPECT_EQ(cache.find(font, glyph_of(*font, 'a'), 0, {}), first) << "gray glyphs fit any color";
    EXPECT_EQ(cache.find(font, glyph_of(*font, ' '), 0, red)->image.data, nullptr);
}

TEST_F(GlyphTest, StaysWithinItsLimit) {
    std::set<std::uint64_t> ids;
    std::uint64_t now = 1'000'000;
    for (int size = 20; size < 220; size += 2) {
        const auto sized =
            book.primary(book.family("sans-serif", 400, false), static_cast<float>(size));
        for (char32_t c = 'A'; c <= 'Z'; ++c)
            ids.insert(cache.find(sized, glyph_of(*sized, c), 0, red)->image.id);
        cache.finish_drawing(now += 2 * GlyphCache::recent_ms);
        EXPECT_LE(cache.bytes(), GlyphCache::most_bytes);
    }
    EXPECT_EQ(ids.size(), 100U * 26U) << "an id is never used twice";
    EXPECT_GT(cache.bytes(), GlyphCache::most_bytes / 4) << "recent ones stay";

    // Even one glyph that is too large by itself can be drawn.
    const auto huge = book.primary(book.family("sans-serif", 400, false), 1024);
    EXPECT_GT(cache.find(huge, glyph_of(*huge, 'M'), 0, red)->image.width, 500);
    cache.finish_drawing(now);
    cache.finish_drawing(now + 2 * GlyphCache::recent_ms);
    EXPECT_LE(cache.bytes(), GlyphCache::most_bytes);
}

TEST_F(GlyphTest, KeepsWhatIsOnTheScreen) {
    const auto large = book.primary(book.family("sans-serif", 400, false), 200);
    // Each letter is a text of its own, as in a grid.
    const auto frame = [&](std::uint64_t now) {
        std::vector<std::uint64_t> ids;
        for (char32_t c = '!'; c <= '~'; ++c) {
            ids.push_back(cache.find(large, glyph_of(*large, c), 0, red)->image.id);
            cache.finish_drawing(now);
        }
        return ids;
    };
    std::uint64_t now = 1'000'000;
    const auto first = frame(now);
    ASSERT_GT(cache.bytes(), GlyphCache::most_bytes);
    for (int i = 0; i < 20; ++i)
        EXPECT_EQ(frame(now += GlyphCache::recent_ms / 2), first) << "drawn again in frame " << i;

    // Something else is on the screen now.
    for (int i = 0; i < 5; ++i) {
        cache.find(font, glyph_of(*font, 'a'), 0, red);
        cache.finish_drawing(now += GlyphCache::recent_ms / 2);
    }
    EXPECT_LE(cache.bytes(), GlyphCache::most_bytes);
}

TEST_F(GlyphTest, EvenAFullScreenHasALimit) {
    for (int size = 300; size < 400; size += 2) {
        const auto sized =
            book.primary(book.family("sans-serif", 400, false), static_cast<float>(size));
        for (char32_t c = 'A'; c <= 'Z'; ++c)
            cache.find(sized, glyph_of(*sized, c), 0, red);
        cache.finish_drawing(1);
        EXPECT_LE(cache.bytes(), GlyphCache::most_recent_bytes);
    }
}

TEST_F(GlyphTest, ShrinkFreesAFullScreenAtOnce) {
    const auto large = book.primary(book.family("sans-serif", 400, false), 200);
    for (char32_t c = '!'; c <= '~'; ++c) {
        cache.find(large, glyph_of(*large, c), 0, red);
        cache.finish_drawing(1);
    }
    ASSERT_GT(cache.bytes(), GlyphCache::most_bytes);
    cache.shrink(); // the only call if nothing is drawn afterwards
    EXPECT_LE(cache.bytes(), GlyphCache::most_bytes);
    EXPECT_GT(cache.bytes(), 0U);
}

TEST_F(GlyphTest, ShrinkKeepsWhatIsInUse) {
    const auto a = glyph_of(*font, 'a'), b = glyph_of(*font, 'b');
    const auto id = cache.find(font, a, 0, red)->image.id;
    cache.find(font, b, 0, red);
    cache.finish_drawing(0);
    cache.shrink();
    cache.find(font, a, 0, red);
    cache.finish_drawing(0);
    cache.shrink();
    const auto one = cache.bytes();
    EXPECT_GT(one, 0U);
    EXPECT_EQ(cache.find(font, a, 0, red)->image.id, id);
    EXPECT_EQ(cache.bytes(), one);
    cache.find(font, b, 0, red);
    EXPECT_GT(cache.bytes(), one);
}

TEST_F(GlyphTest, EveryKindOfColorFont) {
    for (const char *name : {"chromacheck-cbdt.ttf", "chromacheck-colr.ttf", "chromacheck-sbix.ttf",
                             "colr-gradient-alpha.ttf"}) {
        for (const float size : {16.0F, 40.0F, 200.0F}) {
            const auto colored = test_font(name, size);
            ASSERT_TRUE(colored) << name;
            const auto *glyph = cache.find(colored, 1, 0, red);
            ASSERT_NE(glyph->image.data, nullptr) << name;
            EXPECT_TRUE(glyph->image.colored) << name;
            EXPECT_NEAR(static_cast<float>(glyph->image.height), size, size / 2) << name;
            const auto *middle =
                glyph->image.data +
                static_cast<std::ptrdiff_t>(glyph->image.height / 2) * glyph->image.stride +
                static_cast<std::ptrdiff_t>(glyph->image.width / 2) * 4;
            EXPECT_GT(middle[3], 0) << name;
            for (int channel = 0; channel < 3; ++channel)
                EXPECT_LE(middle[channel], middle[3]) << "premultiplied";
            cache.finish_drawing(0);
        }
    }
}

TEST_F(GlyphTest, GradientsAreTheRightWayUp) {
    // The colors turn from red at the right over the top to blue.
    const auto sweep = test_font("colr-sweep-alpha.ttf", 40);
    ASSERT_TRUE(sweep);
    const auto &image = cache.find(sweep, 1, 0, red)->image;
    ASSERT_NE(image.data, nullptr);
    ASSERT_TRUE(image.colored);
    const auto pixel = [&](int x, int y) {
        return image.data + static_cast<std::ptrdiff_t>(y) * image.stride +
               static_cast<std::ptrdiff_t>(x) * 4;
    };
    const auto *top = pixel(image.width / 2, 1);
    const auto *bottom = pixel(image.width / 2, image.height - 2);
    EXPECT_GT(top[2], top[0]);
    EXPECT_LT(bottom[2], bottom[0]);
}

TEST(EmojiTest, JoinedEmojiAreOnePicture) {
    auto engine = Engine::create();
    ASSERT_TRUE(engine);
    const auto draw = [&](std::string_view text) {
        TestCanvas canvas(200, 40);
        (*engine)->layout(text, {}, {})->draw(canvas, {0, 0}, {255, 255, 255, 255});
        return canvas.drawn;
    };
    const auto simple = draw("\U0001F600");
    if (simple.size() != 1 || !simple[0].colored)
        GTEST_SKIP() << "no font with colored emoji";
    for (const std::string_view emoji :
         {"\U0001F468\u200D\U0001F469\u200D\U0001F467", // a family
          "\U0001F1E9\U0001F1EA",                       // a flag
          "\U0001F44D\U0001F3FD",                       // a thumb with a skin tone
          "\u2764\uFE0F", "1\uFE0F\u20E3",
          "\U0001F3F4\U000E0067\U000E0062\U000E0073\U000E0063\U000E0074\U000E007F"}) {
        const auto drawn = draw(emoji);
        ASSERT_EQ(drawn.size(), 1U) << emoji;
        EXPECT_TRUE(drawn[0].colored) << emoji;
    }
    const auto width = [&](std::string_view text) {
        return (*engine)->layout(text, {}, {})->width();
    };
    EXPECT_LT(width("\U0001F600 \U0001F600"), 2.5F * width("\U0001F600"))
        << "spaces between emoji are ordinary ones";
    // These ask for text, or are ordinary text.
    for (const std::string_view text : {"\U0001F600\uFE0E", "1", "#", "\u2764"})
        for (const auto &glyph : draw(text))
            EXPECT_FALSE(glyph.colored) << text;
}

} // namespace
