// Pango lays out the same text, and both have to agree. Where Minnow differs on
// purpose, the test says why.
#include "test_canvas.hpp"
#include "text/layout.hpp"
#include "text/text.hpp"
#include "text/unicode.hpp"

#include <gtest/gtest.h>
#include <pango/pangocairo.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdlib>
#include <memory>
#include <string>
#include <vector>

using namespace minnow;
using text::Options;
using text::Shorten;
using text::Span;
using text::Style;
using text::Wrap;

namespace {

struct Free {
    void operator()(cairo_surface_t *surface) const { cairo_surface_destroy(surface); }
    void operator()(cairo_t *cairo) const { cairo_destroy(cairo); }
    void operator()(cairo_font_options_t *options) const { cairo_font_options_destroy(options); }
    void operator()(PangoFontDescription *font) const { pango_font_description_free(font); }
    void operator()(PangoAttrList *list) const { pango_attr_list_unref(list); }
    void operator()(PangoLayoutIter *iter) const { pango_layout_iter_free(iter); }
    void operator()(PangoLayout *layout) const { g_object_unref(layout); }
    void operator()(PangoContext *context) const { g_object_unref(context); }
};
template <typename T> using Pointer = std::unique_ptr<T, Free>;

float pixels(int units) {
    return static_cast<float>(units) / PANGO_SCALE;
}
int units(float pixels) {
    return static_cast<int>(std::lround(pixels * PANGO_SCALE));
}

struct Sample {
    const char *name;
    const char *text;
    // Whether Pango finds the same places inside of words. It does not for Thai,
    // where it uses a dictionary, and where it separates vowel signs from their
    // letter or cuts ligatures.
    bool same_cuts = true;
    // How much wider or narrower it may be, as a part of the font size.
    float tolerance = 0;
    // The language that Minnow guesses for Chinese characters from the text.
    // Pango has to be told, or it shows them as in the user's language.
    const char *language = nullptr;
};

constexpr auto samples = std::to_array<Sample>({
    {"latin", "The quick brown fox jumps over the lazy dog."},
    {"kerning", "AVATAR To We Yo. LT P, \"T.\" 11.7"},
    {"accents", "Crème brûlée, Łódź, ångström, Žižek, tiếng Việt, İstanbul"},
    {"combining accents", "Cre\u0300me bru\u0302le\u0301e a\u0323\u0302 x\u0307\u0323"},
    {"ligatures", "office affluent fjord ﬁ ﬂ"},
    {"digits", "10:31 0123456789 1/2 50% -3.14"},
    {"greek", "Ξεσκεπάζω την ψυχοφθόρα βδελυγμία ἀρχή"},
    {"cyrillic", "Съешь ещё этих мягких французских булок, їжак"},
    {"hebrew", "שלום עולם, מה שלומך?"},
    {"hebrew vowels", "שָׁלוֹם עֲלֵיכֶם"},
    {"arabic", "السلام عليكم ورحمة الله وبركاته"},
    {"arabic vowels", "بِسْمِ اللَّهِ الرَّحْمَنِ الرَّحِيمِ"},
    {"persian", "سلام دنیا، حال شما چطور است؟ ۱۲۳"},
    // Letters from two fallback fonts, with spaces between them that could be in
    // either. Minnow takes the one before the space, unless it has emoji.
    {"urdu", "یہ اردو میں ایک جملہ ہے۔", true, 0.03F},
    {"english with hebrew", "The title is \"מפתח מעבר\" in Hebrew, 42 words"},
    {"arabic with english", "برنامج main.cpp - editor (نسخة 12.5) جديد"},
    {"hebrew then english", "עברית then English עברית"},
    {"brackets", "אבג (abc) [דהו] {123} <ab>!"},
    {"numbers in hebrew", "מחיר 1,234.56 ₪ או 20-30%"},
    {"embedding", "one \u202Btwo שתיים three\u202C four \u2067חמש 5\u2069 six"},
    {"devanagari", "क्षत्रिय नमस्ते हिन्दी श्री", false},
    {"bengali", "বাংলা ভাষা ক্ষমা স্ত্রী", false},
    {"tamil", "தமிழ் மொழி கொடு ஸ்ரீ", false},
    {"thai", "ภาษาไทยง่ายนิดเดียว น้ำ กี่", false},
    {"lao", "ພາສາລາວ ເບີ່ງ ນ້ຳ", false},
    {"khmer", "ភាសាខ្មែរ ស្ត្រី", false},
    {"burmese", "မြန်မာဘာသာ ကြွေ", false},
    {"korean", "한국어 텍스트 제목"},
    {"japanese", "漢字かな交じり文、カタカナ。「引用」です", true, 0, "ja"},
    {"chinese", "中文标题，汉字很多。第二句话！", true, 0, "zh-cn"},
    {"symbols", "← → ↑ ↓ ✓ ✗ ★ ∞ ≠ ≤ € ™ © …"},
    {"emoji",
     "a 😀 👨‍👩‍👧‍👦 🇩🇪🇫🇷 👍🏽 ❤️ ❤ 1️⃣ ☺ "
     "🏴󠁧󠁢󠁳󠁣󠁴󠁿",
     true, 0.12F},
});

struct Size {
    float width, above, below; // the last two from the baseline of the first line
    int lines;
    float height() const { return above + below; }
};

Size size(PangoLayout *layout) {
    PangoRectangle rect{};
    pango_layout_get_extents(layout, nullptr, &rect);
    const float baseline = pixels(pango_layout_get_baseline(layout));
    return {pixels(rect.width), baseline, pixels(rect.height) - baseline,
            pango_layout_get_line_count(layout)};
}

const text::FinishedLayout &inside(const text::Layout &layout) {
    return static_cast<const text::FinishedLayout &>(layout);
}

std::vector<std::size_t> line_starts(const text::Layout &layout) {
    std::vector<std::size_t> starts;
    for (const auto &line : inside(layout).lines_)
        starts.push_back(line.begin);
    return starts;
}

std::vector<std::size_t> line_starts(PangoLayout *layout) {
    std::vector<std::size_t> starts;
    for (int i = 0; i < pango_layout_get_line_count(layout); ++i)
        starts.push_back(static_cast<std::size_t>(
            pango_layout_line_get_start_index(pango_layout_get_line_readonly(layout, i))));
    return starts;
}

// The bytes at which a character starts, and the size of the text.
std::vector<std::size_t> character_starts(std::string_view text) {
    std::vector<char32_t> characters;
    std::vector<std::size_t> offsets;
    for (std::size_t at = 0; at < text.size();) {
        const auto [character, length] = text::decode(text, at);
        characters.push_back(character);
        offsets.push_back(at);
        at += length;
    }
    offsets.push_back(text.size());
    std::vector<std::uint8_t> bounds(characters.size() + 1);
    text::find_graphemes(characters, bounds);
    std::vector<std::size_t> starts;
    for (std::size_t i = 0; i < bounds.size(); ++i)
        if ((bounds[i] & text::boundary::grapheme) != 0)
            starts.push_back(offsets[i]);
    return starts;
}

// Whether a box is shown for a character that no font has.
bool has_boxes(const text::Layout &layout) {
    return std::ranges::any_of(inside(layout).pieces_, [](const auto &piece) {
        return piece.run && std::ranges::contains(piece.run->glyphs, 0U, &text::ShapedGlyph::id);
    });
}

// The bytes that an ellipsis stands for.
struct Cut {
    std::size_t begin = 0, end = 0;
};

Cut cut(const text::Layout &layout) {
    for (const auto &piece : inside(layout).pieces_)
        if (piece.ellipsis)
            return {piece.begin, piece.end};
    return {};
}

Cut cut(PangoLayout *layout) {
    const Pointer<PangoLayoutIter> iter(pango_layout_get_iter(layout));
    do {
        const auto *run = pango_layout_iter_get_run_readonly(iter.get());
        if (run != nullptr && (run->item->analysis.flags & PANGO_ANALYSIS_FLAG_IS_ELLIPSIS) != 0)
            return {static_cast<std::size_t>(run->item->offset),
                    static_cast<std::size_t>(run->item->offset + run->item->length)};
    } while (pango_layout_iter_next_run(iter.get()) != 0);
    return {};
}

class PangoTest : public testing::Test {
  protected:
    static void SetUpTestSuite() {
        setenv("LC_ALL", "en_US.UTF-8", 1);
        auto created = text::Engine::create();
        if (created)
            engine_ = std::move(*created);
    }
    static void TearDownTestSuite() {
        engine_.reset();
        pango_cairo_font_map_set_default(nullptr);
        cairo_debug_reset_static_data();
    }

    void SetUp() override {
        if (!engine_)
            GTEST_SKIP() << "no fonts";
    }

    static bool has_family(const char *name) {
        PangoFontFamily **families = nullptr;
        int count = 0;
        pango_font_map_list_families(pango_cairo_font_map_get_default(), &families, &count);
        const bool found = std::any_of(families, families + count, [&](PangoFontFamily *family) {
            return g_ascii_strcasecmp(pango_font_family_get_name(family), name) == 0;
        });
        g_free(families);
        return found;
    }

    // A named family, because Pango picks another main font for each language if
    // the family is only "sans-serif". Minnow keeps to one, as browsers do.
    static Style style(float size = 13) {
        static const std::string family = has_family("Noto Sans") ? "Noto Sans" : "DejaVu Sans";
        Style style;
        style.family = family;
        style.size = size;
        return style;
    }

    static Pointer<PangoContext> make_context(cairo_t *cairo) {
        Pointer<PangoContext> context(
            cairo != nullptr ? pango_cairo_create_context(cairo)
                             : pango_font_map_create_context(pango_cairo_font_map_get_default()));
        const Pointer<cairo_font_options_t> options(cairo_font_options_create());
        cairo_font_options_set_antialias(options.get(), CAIRO_ANTIALIAS_GRAY);
        cairo_font_options_set_hint_style(options.get(), CAIRO_HINT_STYLE_SLIGHT);
        cairo_font_options_set_hint_metrics(options.get(), CAIRO_HINT_METRICS_OFF);
        pango_cairo_context_set_font_options(context.get(), options.get());
        pango_cairo_context_set_resolution(context.get(), 72);
        pango_context_set_round_glyph_positions(context.get(), FALSE);
        pango_context_set_language(context.get(), pango_language_from_string("en-us"));
        return context;
    }

    static Pointer<PangoFontDescription> describe(const Style &style) {
        Pointer<PangoFontDescription> font(pango_font_description_new());
        pango_font_description_set_family(font.get(), style.family.c_str());
        pango_font_description_set_absolute_size(font.get(), units(style.size));
        pango_font_description_set_weight(font.get(), static_cast<PangoWeight>(style.weight));
        pango_font_description_set_style(font.get(),
                                         style.italic ? PANGO_STYLE_ITALIC : PANGO_STYLE_NORMAL);
        return font;
    }

    static Pointer<PangoLayout> pango(const std::string &text, const Style &style,
                                      const Options &options, std::span<const Span> spans = {},
                                      const char *language = nullptr, cairo_t *cairo = nullptr) {
        const auto context = make_context(cairo);
        Pointer<PangoLayout> layout(pango_layout_new(context.get()));
        pango_layout_set_font_description(layout.get(), describe(style).get());
        pango_layout_set_text(layout.get(), text.data(), static_cast<int>(text.size()));
        const Pointer<PangoAttrList> attributes(pango_attr_list_new());
        const auto add = [&](PangoAttribute *attribute, std::size_t begin, std::size_t end) {
            attribute->start_index = static_cast<guint>(begin);
            attribute->end_index = static_cast<guint>(end);
            pango_attr_list_insert(attributes.get(), attribute);
        };
        // Minnow never adds hyphens where it has to break a word.
        add(pango_attr_insert_hyphens_new(FALSE), 0, text.size());
        if (style.letter_spacing != 0)
            add(pango_attr_letter_spacing_new(units(style.letter_spacing)), 0, text.size());
        if (language != nullptr)
            add(pango_attr_language_new(pango_language_from_string(language)), 0, text.size());
        for (const auto &span : spans)
            add(pango_attr_font_desc_new(describe(span.style).get()), span.begin, span.end);
        pango_layout_set_attributes(layout.get(), attributes.get());
        if (options.max_width > 0)
            pango_layout_set_width(layout.get(), units(options.max_width));
        // Pango knows no "do not wrap" for a layout with a width, only a limit of one line.
        pango_layout_set_wrap(layout.get(), options.wrap == Wrap::anywhere ? PANGO_WRAP_CHAR
                                                                           : PANGO_WRAP_WORD_CHAR);
        if (options.max_width > 0 && (options.wrap == Wrap::none || options.max_lines > 0)) {
            pango_layout_set_ellipsize(layout.get(),
                                       options.shorten == Shorten::end      ? PANGO_ELLIPSIZE_END
                                       : options.shorten == Shorten::middle ? PANGO_ELLIPSIZE_MIDDLE
                                       : options.shorten == Shorten::start  ? PANGO_ELLIPSIZE_START
                                                                            : PANGO_ELLIPSIZE_NONE);
            pango_layout_set_height(layout.get(),
                                    options.wrap == Wrap::none ? -1 : -options.max_lines);
        }
        return layout;
    }

    static bool all_fonts_installed(PangoLayout *layout) {
        return pango_layout_get_unknown_glyphs_count(layout) == 0;
    }

    static void expect_same_lines(const Sample &sample, const Style &style, float width,
                                  Wrap wrap) {
        SCOPED_TRACE(std::string(sample.name) + " at " + std::to_string(width) +
                     (wrap == Wrap::word ? " between words" : " anywhere"));
        Options options;
        options.max_width = width;
        options.wrap = wrap;
        const auto theirs = pango(sample.text, style, options);
        if (!all_fonts_installed(theirs.get()))
            return;
        const auto layout = engine_->layout(sample.text, style, options);
        const auto ours = line_starts(*layout);
        // Minnow allows a line to be a tiny bit too wide, because of rounding.
        options.max_width += 0.05F;
        const auto wider = line_starts(pango(sample.text, style, options).get());
        if (ours != wider) {
            EXPECT_EQ(ours, line_starts(theirs.get()));
        }
        EXPECT_LE(layout->width(), width + 0.05F);
    }

    static std::unique_ptr<text::Engine> engine_;
};
std::unique_ptr<text::Engine> PangoTest::engine_;

} // namespace

TEST_F(PangoTest, SizesMatch) {
    for (const auto &sample : samples)
        for (const float size : {13.0F, 16.25F, 19.5F, 26.0F, 48.0F}) {
            SCOPED_TRACE(std::string(sample.name) + " at " + std::to_string(size));
            const auto their_layout = pango(sample.text, style(size), {});
            if (!all_fonts_installed(their_layout.get()))
                continue;
            const auto theirs = ::size(their_layout.get());
            const auto plain = ::size(pango("x", style(size), {}).get());
            const auto ours = engine_->layout(sample.text, style(size), {});
            const float below = ours->height() - ours->baseline();
            EXPECT_FALSE(has_boxes(*ours));
            EXPECT_NEAR(ours->width(), theirs.width, 0.05F + sample.tolerance * size);
            // Pango's lines are as tall as the fonts in them. Ours are always as
            // tall as the main font, so that a title in another language does not
            // move, and grow only for letters that need it. Both are whole pixels.
            EXPECT_GE(ours->baseline(), plain.above - 0.51F);
            EXPECT_GE(below, plain.below - 0.51F);
            EXPECT_LE(ours->baseline(), std::max(plain.above, theirs.above) + 1);
            EXPECT_LE(below, std::max(plain.below, theirs.below) + 1);
        }
}

TEST_F(PangoTest, NewlinesTabsAndEmptyTextMatch) {
    for (const std::string text : {"",
                                   " ",
                                   "  a  ",
                                   "a",
                                   "a\n",
                                   "\n",
                                   "\n\n",
                                   "a\nb",
                                   "a\r\nb",
                                   "a\rb",
                                   "a\n\nb",
                                   "a\u2028b",
                                   "a\u2029b",
                                   "a\tb",
                                   "\ta",
                                   "\t\tx",
                                   "longer text\tx",
                                   "a\t",
                                   "א\tב",
                                   "a b\t c",
                                   "a\u200Bb",
                                   "a\u00ADb",
                                   "\u0301",
                                   "a\u0301\u0302\u0303",
                                   "\u202Eabc",
                                   "first\nשנייה\nthird"}) {
        SCOPED_TRACE(testing::PrintToString(text));
        const auto layout = pango(text, style(), {});
        if (!all_fonts_installed(layout.get()))
            continue;
        const auto theirs = size(layout.get());
        const auto ours = engine_->layout(text, style(), {});
        EXPECT_NEAR(ours->width(), theirs.width, 0.05F);
        EXPECT_EQ(ours->lines(), theirs.lines);
        // Each of our lines is rounded to whole pixels.
        EXPECT_NEAR(ours->height(),
                    size(pango("x", style(), {}).get()).height() * static_cast<float>(theirs.lines),
                    static_cast<float>(theirs.lines));
        EXPECT_EQ(line_starts(*ours), line_starts(layout.get()));
    }
}

// DejaVu Sans Mono has the letter meem but not the small alef above it. Pango
// takes only the mark from another font, and Minnow both, so that they fit.
TEST_F(PangoTest, LettersWithRareMarksHaveNoBoxes) {
    const std::string text = "الرَّحْمَ\u0670نِ";
    for (const char *family : {"Noto Sans", "Noto Sans Mono", "DejaVu Sans Mono", "monospace"}) {
        SCOPED_TRACE(family);
        auto style = PangoTest::style();
        style.family = family;
        if (!all_fonts_installed(pango(text, style, {}).get()))
            continue;
        EXPECT_FALSE(has_boxes(*engine_->layout(text, style, {})));
    }
}

// Broken text shows nothing where Pango shows boxes.
TEST_F(PangoTest, ControlCharactersAreInvisible) {
    EXPECT_FLOAT_EQ(engine_->layout("a\x01\x02\x7F\u0080z", style(), {})->width(),
                    engine_->layout("az", style(), {})->width());
}

TEST_F(PangoTest, StylesMatch) {
    int compared = 0;
    // Noto Sans Yi has no bold and no italic.
    for (const char *family : {"Noto Sans", "Noto Serif", "DejaVu Sans", "Adwaita Sans",
                               "Noto Sans CJK JP", "Noto Sans Yi", "sans-serif"})
        for (const int weight : {100, 300, 400, 500, 650, 700, 900})
            for (const bool italic : {false, true}) {
                if (!has_family(family))
                    continue;
                SCOPED_TRACE(std::string(family) + " " + std::to_string(weight) +
                             (italic ? " italic" : ""));
                Style style;
                style.family = family;
                style.weight = weight;
                style.italic = italic;
                const std::string text = "Hamburgefons AV To 123 ꀀꀁꀂ";
                const auto layout = pango(text, style, {});
                if (!all_fonts_installed(layout.get()))
                    continue;
                EXPECT_NEAR(engine_->layout(text, style, {})->width(), size(layout.get()).width,
                            0.05F);
                ++compared;
            }
    if (compared == 0)
        GTEST_SKIP() << "none of the fonts are installed";
}

TEST_F(PangoTest, LetterSpacingMatches) {
    for (const float spacing : {-1.0F, 0.5F, 2.0F, 5.0F})
        for (const std::string text :
             {"office affluent", "שלום עולם", "e\u0301a\u0323 x", "a\tb"}) {
            SCOPED_TRACE(text + " " + std::to_string(spacing));
            auto wide = style();
            wide.letter_spacing = spacing;
            const auto layout = pango(text, wide, {});
            if (!all_fonts_installed(layout.get()))
                continue;
            EXPECT_NEAR(engine_->layout(text, wide, {})->width(), size(layout.get()).width, 0.05F);
        }
}

// A Devanagari syllable stays together, and joined Arabic letters stay joined.
// Pango pulls both apart.
TEST_F(PangoTest, LetterSpacingKeepsCharactersWhole) {
    const auto added = [&](const std::string &text) {
        auto wide = style();
        wide.letter_spacing = 5;
        return engine_->layout(text, wide, {})->width() -
               engine_->layout(text, style(), {})->width();
    };
    if (!all_fonts_installed(pango("क्षत्रिय नमस्ते السلام", style(), {}).get()))
        GTEST_SKIP() << "no fonts for Devanagari or Arabic";
    EXPECT_NEAR(added("क्षत्रिय नमस्ते"), 6 * 5, 0.05F);
    EXPECT_NEAR(added("السلام"), 0, 0.05F);
}

TEST_F(PangoTest, SpansMatch) {
    const auto look = [](float size, int weight, bool italic) {
        auto result = style(size);
        result.weight = weight;
        result.italic = italic;
        return result;
    };
    struct Case {
        std::string text;
        std::vector<Span> spans;
    };
    const std::vector<Case> cases = {
        {"one bold word", {{4, 8, look(13, 700, false), {}, false}}},
        {"one big word", {{4, 7, look(26, 400, false), {}, false}}},
        {"one small word", {{4, 9, look(8, 400, false), {}, false}}},
        {"all small", {{0, 9, look(8, 400, false), {}, false}}},
        {"one two three",
         {{0, 7, look(26, 400, false), {}, false}, {4, 13, look(13, 400, true), {}, false}}},
        {"AVAVAV", {{1, 2, look(13, 700, false), {}, false}}},
        {"السلام", {{0, 4, look(13, 700, false), {}, false}}},
    };
    for (const auto &[text, spans] : cases) {
        SCOPED_TRACE(text);
        const auto layout = pango(text, style(), {}, spans);
        if (!all_fonts_installed(layout.get()))
            continue;
        const auto ours = engine_->layout(text, style(), {}, spans);
        EXPECT_NEAR(ours->width(), size(layout.get()).width, 0.05F);
        // Only the main font decides about the height, see SizesMatch.
        if (static_cast<unsigned char>(text[0]) < 0x80) {
            EXPECT_NEAR(ours->height(), size(layout.get()).height(), 1.01F);
        }
    }
}

// A font without kerning, because Minnow measures letters as they are in the
// whole text, and Pango as they are on the finished line.
TEST_F(PangoTest, LinesBreakAtTheSamePlaces) {
    auto monospace = style();
    monospace.family = has_family("Noto Sans Mono") ? "Noto Sans Mono" : "DejaVu Sans Mono";
    for (const auto &sample : samples)
        for (const auto wrap : {Wrap::word, Wrap::anywhere})
            for (int width = 30; width < 400; width += 11)
                if (sample.same_cuts && sample.tolerance == 0)
                    expect_same_lines(sample, monospace, static_cast<float>(width), wrap);
}

TEST_F(PangoTest, LinesOfWordsBreakAtTheSamePlaces) {
    for (const auto &sample : samples)
        for (int width = 100; width < 400; width += 7)
            if (std::string_view(sample.name) != "thai" && sample.tolerance == 0)
                expect_same_lines(sample, style(), static_cast<float>(width), Wrap::word);
}

// Each character begins at the same place, in both directions.
TEST_F(PangoTest, CharactersAreAtTheSamePlaces) {
    for (const auto &sample : samples) {
        // Minnow divides a Burmese syllable evenly between its characters.
        if (std::string_view(sample.name) == "burmese")
            continue;
        SCOPED_TRACE(sample.name);
        const std::string text = sample.text;
        const auto theirs = pango(text, style(), {});
        if (!all_fonts_installed(theirs.get()))
            continue;
        const auto ours = engine_->layout(text, style(), {});
        const auto starts = character_starts(text);
        for (std::size_t i = 0; i + 1 < starts.size(); ++i) {
            PangoRectangle rect{};
            pango_layout_index_to_pos(theirs.get(), static_cast<int>(starts[i]), &rect);
            const auto parts = ours->selection(starts[i], starts[i + 1]);
            if (parts.empty()) {
                EXPECT_EQ(rect.width, 0) << "byte " << starts[i];
                continue;
            }
            ASSERT_EQ(parts.size(), 1U) << "byte " << starts[i];
            // Pango gives right-to-left characters a negative width.
            const float begin = rect.width < 0 ? parts[0].x + parts[0].width : parts[0].x;
            EXPECT_NEAR(begin, pixels(rect.x), 0.05F + sample.tolerance * 13)
                << "byte " << starts[i];
        }
    }
}

// Both cut off about the same, up to how they divide the space in the middle.
TEST_F(PangoTest, ShorteningKeepsAsMuch) {
    for (const auto &sample : samples)
        for (const auto mode : {Shorten::end, Shorten::middle, Shorten::start})
            for (const int lines : {1, 2})
                for (int width = lines == 1 ? 30 : 110; width < 250; width += 13) {
                    if (lines > 1 && !sample.same_cuts)
                        continue;
                    SCOPED_TRACE(std::string(sample.name) + " to " + std::to_string(width) +
                                 ", mode " + std::to_string(static_cast<int>(mode)) + ", lines " +
                                 std::to_string(lines));
                    Options options;
                    options.max_width = static_cast<float>(width);
                    options.shorten = mode;
                    options.wrap = lines == 1 ? Wrap::none : Wrap::word;
                    options.max_lines = lines;
                    const auto theirs = pango(sample.text, style(), options);
                    if (!all_fonts_installed(theirs.get()))
                        continue;
                    const auto ours = engine_->layout(sample.text, style(), options);
                    EXPECT_LE(ours->width(), options.max_width + 0.05F);
                    EXPECT_EQ(ours->shortened(), pango_layout_is_ellipsized(theirs.get()) != 0);

                    const auto starts = character_starts(sample.text);
                    const auto number = [&](std::size_t offset) {
                        return std::ranges::upper_bound(starts, offset) - starts.begin();
                    };
                    const auto [begin, end] = cut(*ours);
                    const auto [their_begin, their_end] = cut(theirs.get());
                    const int nearly = mode == Shorten::middle ? 4 : 2;
                    EXPECT_NEAR(number(begin), number(their_begin), nearly);
                    EXPECT_NEAR(number(end), number(their_end), nearly);
                    EXPECT_LE(number(end) - number(begin),
                              number(their_end) - number(their_begin) + 2);
                    // Never inside of a character.
                    EXPECT_TRUE(std::ranges::binary_search(starts, begin));
                    EXPECT_TRUE(std::ranges::binary_search(starts, end));
                }
}

// FreeType draws the glyphs of both, so only their places can differ.
TEST_F(PangoTest, PicturesMatch) {
    constexpr int width = 700, height = 60;
    constexpr paint::Color color{235, 235, 240, 255};
    for (const auto &sample : samples)
        for (const float size : {13.0F, 16.25F, 19.5F, 26.0F}) {
            // Emoji are made smaller in different ways, and spaces may differ.
            if (sample.tolerance > 0)
                continue;
            SCOPED_TRACE(std::string(sample.name) + " at " + std::to_string(size));
            TestCanvas theirs(width, height), ours(width, height);
            const auto layout = engine_->layout(sample.text, style(size), {});
            layout->draw(ours, {5.3F, 6}, color);
            {
                const Pointer<cairo_surface_t> surface(cairo_image_surface_create_for_data(
                    reinterpret_cast<unsigned char *>(theirs.pixels.data()), CAIRO_FORMAT_ARGB32,
                    width, height, width * 4));
                const Pointer<cairo_t> cairo(cairo_create(surface.get()));
                const auto lines =
                    pango(sample.text, style(size), {}, {}, sample.language, cairo.get());
                if (!all_fonts_installed(lines.get()))
                    continue;
                cairo_set_source_rgb(cairo.get(), color.red / 255.0, color.green / 255.0,
                                     color.blue / 255.0);
                cairo_move_to(cairo.get(), 5.3, std::round(6 + layout->baseline()));
                pango_cairo_show_layout_line(cairo.get(),
                                             pango_layout_get_line_readonly(lines.get(), 0));
            }
            double difference = 0, ink = 0;
            for (std::size_t i = 0; i < ours.pixels.size(); ++i) {
                const auto green = [&](const TestCanvas &canvas) {
                    return static_cast<double>((canvas.pixels[i] >> 8) & 0xffU);
                };
                difference += std::abs(green(ours) - green(theirs));
                ink += std::abs(green(theirs) - 0x18);
            }
            EXPECT_GT(ink, 0);
            // Minnow moves marks up and down by whole pixels, which keeps them
            // sharp, and Cairo by quarters.
            const bool moved = std::ranges::any_of(inside(*layout).pieces_, [](const auto &piece) {
                return piece.run && std::ranges::any_of(piece.run->glyphs, [](const auto &glyph) {
                           return glyph.y != 0;
                       });
            });
            EXPECT_LT(difference / ink, moved ? 0.15 : 0.05);
        }
}

// Letters are drawn at quarters of a pixel, but emoji only at whole ones.
TEST_F(PangoTest, EmojiAreDrawnAtTheNearestPixel) {
    if (!all_fonts_installed(pango("😀", style(), {}).get()))
        GTEST_SKIP() << "no font for emoji";
    const auto layout = engine_->layout("😀", style(), {});
    const auto picture = [&](float x) {
        TestCanvas canvas(40, 30);
        layout->draw(canvas, {x, 0}, {255, 255, 255, 255});
        return canvas.pixels;
    };
    EXPECT_NE(picture(4), picture(5));
    EXPECT_EQ(picture(4.25F), picture(4));
    EXPECT_EQ(picture(4.75F), picture(5));
}
