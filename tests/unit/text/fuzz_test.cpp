#include "test_canvas.hpp"

#include "base/loop.hpp"
#include "text/finder.hpp"
#include "text/font.hpp"
#include "text/glyphs.hpp"
#include "text/layout.hpp"
#include "text/shaper.hpp"
#include "text/text.hpp"
#include "text/unicode.hpp"

#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <csignal>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <format>
#include <fstream>
#include <functional>
#include <limits>
#include <ranges>
#include <set>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

#include <fcntl.h>
#include <hb-ot.h>
#include <linux/fuse.h>
#include <sched.h>
#include <sys/mount.h>
#include <sys/resource.h>
#include <sys/wait.h>
#include <unistd.h>

// Throws broken text, styles and fonts at the text layer. By default it does a
// few rounds that are always the same. To look for new problems:
//
//   MINNOW_FUZZ_SECONDS=60 MINNOW_FUZZ_SEED=1000 test-fuzz --gtest_filter='Fuzz.*'
//
// Every round has its own seed, which is printed when something goes wrong.
// Run that round alone with MINNOW_FUZZ_SEED=that and MINNOW_FUZZ_ROUNDS=1.
// MINNOW_FUZZ_FONTS adds all the fonts of a folder.

extern "C" [[gnu::weak]] void __sanitizer_set_death_callback(void (*)());

namespace minnow::text {
namespace {

using namespace std::chrono_literals;
namespace fs = std::filesystem;

constexpr float infinite = std::numeric_limits<float>::infinity();
constexpr float not_a_number = std::numeric_limits<float>::quiet_NaN();

std::uint64_t round_seed = 0;

void print_seed() {
    std::array<char, 64> text{};
    const auto size =
        std::snprintf(text.data(), text.size(), "\nfailed in the round with seed %llu\n",
                      static_cast<unsigned long long>(round_seed));
    [[maybe_unused]] const auto written =
        write(STDERR_FILENO, text.data(), static_cast<std::size_t>(size));
}

std::uint64_t setting(const char *name, std::uint64_t otherwise) {
    const char *value = std::getenv(name);
    return value == nullptr ? otherwise : std::strtoull(value, nullptr, 10);
}

class Random {
  public:
    explicit Random(std::uint64_t seed) : state_(seed * 0x9e3779b97f4a7c15 + 1) {}
    std::uint64_t next() {
        state_ += 0x9e3779b97f4a7c15;
        auto value = state_;
        value = (value ^ (value >> 30)) * 0xbf58476d1ce4e5b9;
        value = (value ^ (value >> 27)) * 0x94d049bb133111eb;
        return value ^ (value >> 31);
    }
    std::size_t below(std::size_t end) { return end == 0 ? 0 : next() % end; }
    bool one_in(std::size_t count) { return below(count) == 0; }
    float between(float low, float high) {
        return low + (high - low) * static_cast<float>(next() >> 40) / static_cast<float>(1 << 24);
    }
    template <typename T> const T &any(std::span<const T> values) {
        return values[below(values.size())];
    }

  private:
    std::uint64_t state_;
};

// Calls the function with one generator after another, for the wanted time.
void run_rounds(std::size_t rounds, const std::function<void(Random &)> &round) {
    if (&__sanitizer_set_death_callback != nullptr)
        __sanitizer_set_death_callback(print_seed);
    const auto fail = [](int number) {
        print_seed();
        std::signal(number, SIG_DFL);
        raise(number);
    };
    for (const int number : {SIGSEGV, SIGBUS, SIGABRT, SIGFPE, SIGALRM})
        if (number == SIGALRM || &__sanitizer_set_death_callback == nullptr)
            std::signal(number, fail);
    const auto first = setting("MINNOW_FUZZ_SEED", 1);
    const std::chrono::seconds time(setting("MINNOW_FUZZ_SECONDS", 0));
    rounds = setting("MINNOW_FUZZ_ROUNDS", rounds);
    const auto start = std::chrono::steady_clock::now();
    for (std::size_t i = 0;
         time > 0s ? std::chrono::steady_clock::now() - start < time : i < rounds; ++i) {
        round_seed = first + i;
        alarm(60); // a round that hangs
        Random random(round_seed);
        round(random);
        if (testing::Test::HasFailure()) {
            print_seed();
            break;
        }
    }
    alarm(0);
    for (const int number : {SIGSEGV, SIGBUS, SIGABRT, SIGFPE, SIGALRM})
        if (number == SIGALRM || &__sanitizer_set_death_callback == nullptr)
            std::signal(number, SIG_DFL);
    if (time > 0s)
        std::printf("%llu rounds from seed %llu\n",
                    static_cast<unsigned long long>(round_seed - first + 1),
                    static_cast<unsigned long long>(first));
}

void append(std::string &text, char32_t c) {
    // Also encodes numbers that are not characters.
    const auto byte = [&](char32_t value) { text += static_cast<char>(value); };
    if (c < 0x80) {
        byte(c);
    } else if (c < 0x800) {
        byte(0xc0 | c >> 6);
        byte(0x80 | (c & 0x3f));
    } else if (c < 0x10000) {
        byte(0xe0 | c >> 12);
        byte(0x80 | (c >> 6 & 0x3f));
        byte(0x80 | (c & 0x3f));
    } else {
        byte(0xf0 | (c >> 18 & 7));
        byte(0x80 | (c >> 12 & 0x3f));
        byte(0x80 | (c >> 6 & 0x3f));
        byte(0x80 | (c & 0x3f));
    }
}

const std::vector<std::string> &unicode_lines() {
    static const auto lines = [] {
        std::vector<std::string> result;
        for (const char *name : {"GraphemeBreakTest.txt", "LineBreakTest.txt", "WordBreakTest.txt",
                                 "BidiCharacterTest.txt"}) {
            std::ifstream file(fs::path(UNICODE_TESTS) / name);
            std::string line;
            for (std::size_t number = 0; std::getline(file, line); ++number) {
                if (line.empty() || line.front() == '#' || (line.size() > 200 && number % 7 != 0) ||
                    result.size() > 40'000)
                    continue;
                line.resize(std::min(line.find_first_of("#;"), line.size()));
                std::string text;
                for (std::size_t at = 0; at < line.size();) {
                    if (std::isxdigit(static_cast<unsigned char>(line[at])) == 0) {
                        ++at;
                        continue;
                    }
                    char *end = nullptr;
                    append(text, static_cast<char32_t>(std::strtoul(&line[at], &end, 16)));
                    at = static_cast<std::size_t>(end - line.data());
                }
                result.push_back(std::move(text));
            }
        }
        return result;
    }();
    return lines;
}

struct CharacterPool {
    char32_t first, last;
};

constexpr auto pools = std::to_array<CharacterPool>({
    {0x20, 0x7e},         {'a', 'z'},         {' ', ' '},           {'\t', '\r'},
    {0x00, 0x1f},         {0x80, 0xff},       {0x100, 0x24f},       {0x300, 0x36f},
    {0x1ab0, 0x1ace},     {0x400, 0x4ff},     {0x5d0, 0x5ea},       {0x5b0, 0x5c7},
    {0x620, 0x64a},       {0x64b, 0x65f},     {0x660, 0x669},       {0x710, 0x74a},
    {0x900, 0x97f},       {0x980, 0x9ff},     {0xb80, 0xbff},       {0xe00, 0xe5b},
    {0xe80, 0xedf},       {0xf00, 0xfff},     {0x1000, 0x109f},     {0x1100, 0x11ff},
    {0x1780, 0x17ff},     {0x1800, 0x18aa},   {0x200b, 0x200f},     {0x2028, 0x202f},
    {0x2060, 0x2069},     {0x200d, 0x200d},   {0x2000, 0x200a},     {0x2010, 0x2027},
    {0x20d0, 0x20f0},     {0x2190, 0x21ff},   {0x2200, 0x22ff},     {0x2600, 0x27bf},
    {0x3000, 0x303f},     {0x3040, 0x30ff},   {0x4e00, 0x9fff},     {0xac00, 0xd7a3},
    {0xd800, 0xdfff},     {0xe000, 0xe100},   {0xfe00, 0xfe0f},     {0xfb1d, 0xfdff},
    {0xfff0, 0xffff},     {0x10a00, 0x10a5f}, {0x1e900, 0x1e95f},   {0x1f1e6, 0x1f1ff},
    {0x1f300, 0x1f6ff},   {0x1f900, 0x1faff}, {0x1f3fb, 0x1f3ff},   {0x20000, 0x2a6df},
    {0xe0000, 0xe007f},   {0xe0100, 0xe01ef}, {0x10fff0, 0x10ffff}, {0, 0x10ffff},
    {0x110000, 0x1fffff},
});

constexpr auto samples = std::to_array<std::string_view>({
    "Thu 24 Dec  10:31",
    "The quick brown fox jumps over the lazy dog.",
    "https://example.org/a/very/long/path?with=things&and=more#here",
    "漢字かな交じり文は、行の途中で折り返せます。「引用」",
    "中文的换行规则（标点）不能在行首。",
    "한국어 문장은 띄어쓰기가 있습니다.",
    "السلام عليكم ورحمة الله وبركاته",
    "مرحبا (test) 123 لا إله",
    "שלום עולם (סוגריים) 42% abc",
    "नमस्ते दुनिया क्षत्रिय",
    "ภาษาไทยไม่มีการเว้นวรรคระหว่างคำ",
    "ភាសាខ្មែរ မြန်မာဘာသာ ລາວ",
    "বাংলা தமிழ் తెలుగు ಕನ್ನಡ മലയാളം සිංහල",
    "ελληνικά кириллица հայերեն ქართული",
    "👨‍👩‍👧‍👦👍🏽🇩🇪🇫🇷❤️‍🔥1️⃣"
    "\U0001f3f4\U000e0067\U000e0062\U000e0073\U000e0063\U000e0074\U000e007f😀\ufe0e",
    "e\u0301a\u0308\u0323 ﬁ ﬃ office AV To",
    "\u202eabc\u202c \u2067אבג\u2069 \u2068x\u2069",
    "a\tb\tc\nsecond\r\nthird\r\n\nlast\n",
    "ᠮᠣᠩᠭᠣᠯ ߒߞߏ 𞤀𞤣𞤤𞤢𞤥 ܣܘܪܝܝܐ",
});

std::string any_text(Random &random) {
    std::string text;
    const auto length = random.one_in(12) ? random.below(1500) : random.below(48);
    switch (random.below(10)) {
    case 0: // bytes
        for (std::size_t i = 0; i < length; ++i)
            text += static_cast<char>(random.next());
        break;
    case 1: { // the same kind of character again and again
        const auto &pool = pools[random.below(pools.size())];
        if (random.one_in(2))
            append(text, 'a');
        for (std::size_t i = 0; i < length; ++i)
            append(text, pool.first + static_cast<char32_t>(
                                          random.below(std::size_t{pool.last - pool.first} + 1)));
        break;
    }
    case 2: // the same character again and again
    {
        const auto &pool = pools[random.below(pools.size())];
        const auto c = pool.first +
                       static_cast<char32_t>(random.below(std::size_t{pool.last - pool.first} + 1));
        for (std::size_t i = 0; i < length; ++i)
            append(text, c);
        break;
    }
    case 3:
    case 4: { // a few kinds mixed
        std::array<CharacterPool, 4> chosen{};
        for (auto &pool : chosen)
            pool = pools[random.below(pools.size())];
        for (std::size_t i = 0; i < length; ++i) {
            const auto &pool = chosen[random.below(chosen.size())];
            append(text, pool.first + static_cast<char32_t>(
                                          random.below(std::size_t{pool.last - pool.first} + 1)));
        }
        break;
    }
    case 5:
        for (std::size_t i = random.below(4) + 1; i > 0; --i)
            text += unicode_lines()[random.below(unicode_lines().size())];
        break;
    default:
        for (std::size_t i = random.below(5) + 1; i > 0; --i) {
            text += samples[random.below(samples.size())];
            if (random.one_in(2))
                text += ' ';
        }
    }
    if (random.one_in(3))
        for (std::size_t i = random.below(6); i > 0 && !text.empty(); --i) {
            const auto at = random.below(text.size());
            switch (random.below(4)) {
            case 0:
                text[at] = static_cast<char>(random.next());
                break;
            case 1:
                text.erase(at, random.below(4) + 1);
                break;
            case 2:
                text.insert(at, text.substr(random.below(text.size()), random.below(8)));
                break;
            default:
                text.resize(at);
            }
        }
    if (random.one_in(400))
        while (text.size() < 300'000)
            text += text.empty() ? std::string("x") : text;
    return text;
}

float any_number(Random &random, float low, float high) {
    static constexpr auto odd =
        std::to_array<float>({0, -0.0F, 1, -1, 0.001F, -0.001F, 1e-30F, 1e9F, -1e9F, 1e38F,
                              infinite, -infinite, not_a_number});
    return random.one_in(10) ? odd[random.below(odd.size())] : random.between(low, high);
}

Style any_style(Random &random) {
    static constexpr auto families = std::to_array<std::string_view>(
        {"sans-serif", "serif", "monospace", "Noto Sans", "Adwaita Sans", "DejaVu Sans, serif",
         "Noto Sans CJK JP", "Noto Color Emoji", "", ",", ",,,", "\"Noto Serif\"", "'", "\"",
         "No Such Font", "a:b=c", " , sans-serif", "\xff\xfe", "x\0y"});
    Style style;
    if (random.one_in(3))
        style.family = families[random.below(families.size())];
    if (random.one_in(200))
        style.family = std::string(10'000, random.one_in(2) ? ',' : 'a');
    style.size = random.one_in(4) ? any_number(random, 1, 60) : 13;
    if (random.one_in(4))
        style.weight = random.one_in(4) ? static_cast<int>(random.next())
                                        : static_cast<int>(random.below(9) + 1) * 100;
    style.italic = random.one_in(6);
    style.underline = random.one_in(6);
    style.strikethrough = random.one_in(6);
    if (random.one_in(5))
        style.letter_spacing = any_number(random, -3, 10);
    return style;
}

Options any_options(Random &random) {
    Options options;
    options.max_width = random.one_in(3) ? 0 : any_number(random, 1, random.one_in(4) ? 20 : 300);
    options.max_lines = random.one_in(2)    ? 0
                        : random.one_in(10) ? static_cast<int>(random.next())
                                            : static_cast<int>(random.below(5));
    options.wrap = static_cast<Wrap>(random.below(3));
    options.shorten = static_cast<Shorten>(random.below(4));
    static constexpr std::array<std::string_view, 5> ellipses{"", "...", " [\u05d0]", "\xe2\x80",
                                                              "a\nb\tc"};
    if (random.one_in(3))
        options.ellipsis = ellipses[random.below(ellipses.size())];
    options.align = static_cast<Align>(random.below(5));
    if (random.one_in(4))
        options.line_height = any_number(random, 0.5F, 3);
    if (random.one_in(4))
        options.tab_width = any_number(random, 0, 12);
    return options;
}

std::vector<Span> any_spans(Random &random, std::size_t size) {
    std::vector<Span> spans;
    if (random.one_in(2))
        return spans;
    for (auto count = random.below(random.one_in(20) ? 40 : 4); count > 0; --count) {
        Span span;
        span.begin = random.one_in(20) ? random.next() : random.below(size + 4);
        span.end = random.one_in(20) ? random.next() : span.begin + random.below(size + 4);
        span.style = random.one_in(2) ? Style{} : any_style(random);
        span.has_color = random.one_in(2);
        span.color = {static_cast<std::uint8_t>(random.next()), 80, 200, 255};
        spans.push_back(span);
    }
    return spans;
}

bool is_hanging_space(char32_t c) {
    return c == ' ' || c == '\t' || c == 0x1680 || (c >= 0x2000 && c <= 0x200a && c != 0x2007) ||
           c == 0x200b || c == 0x205f || c == 0x3000;
}

// What the caret should be able to reach on a line, found without the layout's help.
std::vector<std::size_t> expected_stops(const FinishedLayout &layout,
                                        const FinishedLayout::Line &line) {
    std::vector<char32_t> characters;
    std::vector<std::size_t> offsets;
    for (std::size_t at = line.begin; at < line.end;) {
        const auto [character, length] = decode(layout.text_, at);
        characters.push_back(character);
        offsets.push_back(at);
        at += length;
    }
    std::vector<std::uint8_t> bounds(characters.size() + 1);
    find_graphemes(characters, bounds);
    std::vector<std::size_t> stops;
    for (std::size_t i = 0; i < characters.size(); ++i)
        if (i == 0 || (bounds[i] & boundary::grapheme) != 0)
            stops.push_back(offsets[i]);
    if (!line.wrapped || stops.empty())
        stops.push_back(line.end);
    for (auto i = line.first_piece; i < line.last_piece; ++i)
        if (const auto &piece = layout.pieces_[i]; piece.ellipsis)
            std::erase_if(stops,
                          [&](std::size_t stop) { return stop > piece.begin && stop < piece.end; });
    return stops;
}

// Everything about a layout that can be compared.
std::vector<double> fingerprint(const FinishedLayout &layout) {
    std::vector<double> result{layout.width(), layout.height(), layout.baseline(),
                               static_cast<double>(layout.lines()), layout.shortened() ? 1.0 : 0.0};
    for (const auto &line : layout.lines_)
        for (const double value : {static_cast<double>(line.begin), static_cast<double>(line.end),
                                   static_cast<double>(line.x), static_cast<double>(line.width),
                                   static_cast<double>(line.top), static_cast<double>(line.height)})
            result.push_back(value);
    for (const auto &piece : layout.pieces_) {
        for (const double value : {static_cast<double>(piece.begin), static_cast<double>(piece.end),
                                   static_cast<double>(piece.x), static_cast<double>(piece.width),
                                   static_cast<double>(piece.level)})
            result.push_back(value);
        if (piece.run)
            for (auto i = piece.first_glyph; i < piece.last_glyph; ++i)
                result.push_back(piece.run->glyphs[i].id);
    }
    return result;
}

std::string describe(const FinishedLayout &layout) {
    std::string text = "\ntext:";
    for (std::size_t at = 0; at < layout.text_.size();) {
        const auto [character, length] = decode(layout.text_, at);
        text += std::format(" {:x}", static_cast<std::uint32_t>(character));
        at += length;
    }
    for (const auto &line : layout.lines_) {
        text += std::format("\nline {} to {}, level {}{}:", line.begin, line.end, line.level,
                            line.wrapped ? ", wrapped" : "");
        for (const auto stop : expected_stops(layout, line))
            text += std::format(" {}={:.2f}", stop, layout.caret(stop).x);
        for (auto i = line.first_piece; i < line.last_piece; ++i) {
            const auto &piece = layout.pieces_[i];
            text += std::format("\n  piece {} to {} level {} x {:.2f} width {:.2f}{}", piece.begin,
                                piece.end, piece.level, piece.x, piece.width,
                                piece.ellipsis ? " ellipsis" : "");
        }
    }
    return text + '\n';
}

void check_size(const FinishedLayout &layout, const Options &options, const Style &style) {
    ASSERT_TRUE(std::isfinite(layout.width()) && layout.width() >= 0) << layout.width();
    ASSERT_TRUE(std::isfinite(layout.height()) && layout.height() > 0) << layout.height();
    ASSERT_TRUE(std::isfinite(layout.baseline()));
    ASSERT_GE(layout.lines(), 1);
    if (options.max_lines > 0) {
        ASSERT_LE(layout.lines(), options.max_lines);
    }
    if (!(options.max_width > 0) ||
        (options.wrap == Wrap::none && options.shorten == Shorten::none))
        return;
    // The last letter is not moved closer, so it can stick out by the spacing.
    const float slack =
        0.1F + (std::isfinite(style.letter_spacing) ? std::max(0.0F, -style.letter_spacing) : 0);
    for (const auto &line : layout.lines_) {
        float width = 0;
        std::set<std::size_t> clusters;
        for (auto i = line.first_piece; i < line.last_piece; ++i) {
            const auto &piece = layout.pieces_[i];
            const auto first = decode(layout.text_ + ' ', piece.begin).character;
            bool blank = !piece.ellipsis;
            for (std::size_t at = piece.begin; at < piece.end && blank;) {
                const auto [character, length] = decode(layout.text_, at);
                blank = is_hanging_space(character);
                at += length;
            }
            if (blank || (!piece.run && first == '\t'))
                continue;
            width += piece.width;
            // A color can change in the middle of a ligature, where no glyph starts.
            if (!piece.run || piece.ellipsis)
                clusters.insert(piece.begin);
            else
                for (auto j = piece.first_glyph; j < piece.last_glyph; ++j)
                    clusters.insert(piece.run_begin + piece.run->glyphs[j].cluster);
        }
        if (width <= options.max_width + slack)
            continue;
        // Spaces at the end of the last line keep their width for the caret.
        const auto stops = expected_stops(layout, line);
        auto last = stops.size() - 1;
        while (last > 0 && is_hanging_space(decode(layout.text_ + ' ', stops[last - 1]).character))
            --last;
        // A line can only be cut where both a letter and a cluster of glyphs start.
        // Before the spaces at its end, that does not make it narrower.
        if (std::ranges::none_of(stops, [&](std::size_t stop) {
                return stop > line.begin && stop < stops[last] && clusters.contains(stop);
            }))
            continue;
        const float visible = std::abs(layout.caret(stops[last]).x - layout.caret(line.begin).x);
        ASSERT_LE(visible, options.max_width + slack)
            << "line from " << line.begin << " to " << line.end << describe(layout);
    }
}

void check_caret(const FinishedLayout &layout, Random &random) {
    using Move = Layout::Move;
    const bool one_direction = std::ranges::all_of(
        layout.lines_, [&](const auto &line) { return line.level == layout.lines_.front().level; });
    std::set<std::size_t> all;
    for (const auto &line : layout.lines_) {
        const auto stops = expected_stops(layout, line);
        all.insert(stops.begin(), stops.end());
        if (stops.size() > 200)
            continue;
        std::vector<float> places;
        for (const auto stop : stops) {
            const auto caret = layout.caret(stop);
            ASSERT_TRUE(std::isfinite(caret.x)) << stop;
            ASSERT_GE(caret.y, 0) << stop;
            ASSERT_LE(caret.y + caret.height, layout.height() + 0.01F) << stop;
            ASSERT_EQ(caret.y, line.top) << stop;
            places.push_back(caret.x);
        }
        for (std::size_t i = 0; i < stops.size(); ++i) {
            const auto start = layout.moved(stops[i], Move::line_start);
            const auto end = layout.moved(stops[i], Move::line_end);
            ASSERT_LE(start, stops[i]);
            ASSERT_GE(end, stops[i]);
            const float margin = 0.001F + std::abs(places[i]) * 1e-5F;
            const auto near = std::ranges::count_if(
                places, [&](float x) { return std::abs(x - places[i]) < margin; });
            if (near == 1) {
                ASSERT_EQ(layout.offset_at({places[i], line.top + line.height / 2}), stops[i]);
            }
        }
    }

    for (const auto move : {Move::left, Move::right}) {
        const bool forward = (move == Move::right) == ((layout.lines_.front().level & 1) == 0);
        auto at = forward ? *all.begin() : *all.rbegin();
        if (!one_direction || all.size() > 300)
            continue;
        std::set<std::size_t> seen{at};
        while (true) {
            const auto next = layout.moved(at, move);
            if (next == at)
                break;
            ASSERT_TRUE(seen.insert(next).second) << "came back to " << next << " from " << at;
            at = next;
        }
        ASSERT_EQ(seen, all) << (move == Move::left ? "left" : "right") << describe(layout);
    }

    for (const auto move : {Move::word_left, Move::word_right, Move::up, Move::down}) {
        auto at = random.below(layout.text_.size() + 1);
        for (int i = 0; i < 20; ++i) {
            at = layout.moved(at, move);
            ASSERT_LE(at, layout.text_.size());
        }
    }
}

void check_selection(const FinishedLayout &layout, Random &random) {
    std::vector<float> covered(layout.lines_.size());
    for (const auto &rect : layout.selection(0, layout.text_.size())) {
        ASSERT_TRUE(std::isfinite(rect.x) && rect.width > 0 && std::isfinite(rect.width));
        const auto line = std::ranges::find(layout.lines_, rect.y, &FinishedLayout::Line::top);
        ASSERT_NE(line, layout.lines_.end());
        covered[static_cast<std::size_t>(line - layout.lines_.begin())] += rect.width;
    }
    for (std::size_t i = 0; i < covered.size(); ++i) {
        float width = 0;    // with the letter spacing at the end
        float ellipsis = 0; // for the lines below, which may be selected or not
        for (auto j = layout.lines_[i].first_piece; j < layout.lines_[i].last_piece; ++j) {
            const auto &piece = layout.pieces_[j];
            (piece.begin == piece.end ? ellipsis : width) += piece.width;
        }
        const float slack = 0.1F + width * 1e-3F;
        ASSERT_GE(covered[i], width - slack) << "line " << i << describe(layout);
        ASSERT_LE(covered[i], width + ellipsis + slack) << "line " << i << describe(layout);
    }
    for (int i = 0; i < 4; ++i)
        for (const auto &rect : layout.selection(random.below(layout.text_.size() + 3),
                                                 random.below(layout.text_.size() + 3)))
            ASSERT_TRUE(std::isfinite(rect.x) && std::isfinite(rect.width));
}

void poke(FinishedLayout &layout, Random &random) {
    static constexpr auto numbers =
        std::to_array<float>({0, -1, 5.5F, 1e6F, -1e6F, 1e20F, infinite, -infinite, not_a_number});
    const auto number = [&] { return numbers[random.below(numbers.size())]; };
    for (int i = 0; i < 3; ++i) {
        ASSERT_LE(layout.offset_at({number(), number()}), layout.text_.size());
        const auto offset =
            random.one_in(2) ? random.next() : random.below(layout.text_.size() + 2);
        ASSERT_TRUE(std::isfinite(layout.caret(offset).x));
        ASSERT_LE(layout.moved(offset, static_cast<Layout::Move>(random.below(8))),
                  layout.text_.size());
        layout.selection(offset, random.next());
    }
    TestCanvas canvas(160, 40);
    layout.draw(canvas, {random.between(-40, 80), random.between(-20, 30)}, {255, 255, 255, 255});
    if (random.one_in(4))
        layout.draw(canvas, {number(), number()}, {255, 255, 255, 255});
}

TEST(Fuzz, Layouts) {
    auto engine = Engine::create();
    ASSERT_TRUE(engine) << engine.error().message;
    std::vector<std::unique_ptr<Layout>> kept; // they stay valid
    run_rounds(80, [&](Random &random) {
        const auto text = any_text(random);
        const auto style = any_style(random);
        const auto options = any_options(random);
        const auto spans = any_spans(random, text.size());
        const auto make = [&] { return (*engine)->layout(text, style, options, spans); };
        auto made = make();
        auto &layout = static_cast<FinishedLayout &>(*made);
        ASSERT_NO_FATAL_FAILURE(poke(layout, random));
        ASSERT_NO_FATAL_FAILURE(check_size(layout, options, spans.empty() ? style : Style{}));
        if (text.size() < 5'000) {
            ASSERT_NO_FATAL_FAILURE(check_caret(layout, random));
            ASSERT_NO_FATAL_FAILURE(check_selection(layout, random));
        }
        if (random.one_in(20))
            (*engine)->shrink();
        if (random.one_in(200))
            (*engine)->fonts_changed();
        const auto again = make();
        ASSERT_EQ(fingerprint(layout), fingerprint(static_cast<FinishedLayout &>(*again)));
        if (random.one_in(8))
            kept.push_back(std::move(made));
        if (kept.size() > 16)
            kept.erase(kept.begin() + static_cast<std::ptrdiff_t>(random.below(kept.size())));
        if (!kept.empty() && random.one_in(4)) {
            TestCanvas canvas(160, 40);
            kept[random.below(kept.size())]->draw(canvas, {0, 0}, {255, 255, 255, 255});
        }
    });
    engine->reset();
    TestCanvas canvas(160, 40);
    for (const auto &layout : kept)
        layout->draw(canvas, {0, 0}, {255, 255, 255, 255});
}

// A copy of a font whose bytes can be broken and put back.
class BrokenFont {
  public:
    BrokenFont(const fs::path &font, const fs::path &copy) : path(copy) {
        fs::copy_file(font, copy, fs::copy_options::overwrite_existing);
        fs::permissions(copy, fs::perms::owner_all);
        fd_ = open(copy.c_str(), O_RDWR | O_CLOEXEC);
        size = static_cast<std::size_t>(fs::file_size(copy));
        head_.resize(std::min<std::size_t>(size, 4096));
        read(0, head_);
        std::size_t start = 0;
        if (number(0, 4) == 0x74746366) // "ttcf"
            start = number(12, 4);
        for (std::size_t i = 0; i < number(start + 4, 2); ++i) {
            const auto entry = start + 12 + i * 16;
            tables_.push_back({entry, number(entry + 8, 4), number(entry + 12, 4)});
        }
    }
    ~BrokenFont() {
        close(fd_);
        std::error_code ignored;
        fs::remove(path, ignored);
    }
    BrokenFont(const BrokenFont &) = delete;
    BrokenFont &operator=(const BrokenFont &) = delete;

    void damage(Random &random) {
        for (auto count = random.below(6) + 1; count > 0; --count) {
            const auto any_table = [&]() -> const Table & {
                static constexpr Table all{0, 0, 1};
                return tables_.empty() ? all : tables_[random.below(tables_.size())];
            };
            const auto &table = any_table();
            switch (random.below(8)) {
            case 0: // the list of tables
                change(random.below(head_.size()), {static_cast<std::uint8_t>(random.next())});
                break;
            case 1: { // where a table starts, or how long it is
                std::array<std::uint8_t, 4> value{};
                for (auto &byte : value)
                    byte = random.one_in(2) ? 0 : static_cast<std::uint8_t>(random.next());
                change(table.entry + (random.one_in(2) ? 8 : 12), {value.begin(), value.end()});
                break;
            }
            case 2: // one table in place of another
                if (!tables_.empty()) {
                    std::vector<std::uint8_t> other(8);
                    read(any_table().entry + 8, other);
                    change(table.entry + 8, std::move(other));
                }
                break;
            case 3: // part of a table is gone
                change(table.offset + random.below(table.length),
                       std::vector<std::uint8_t>(random.below(64) + 1,
                                                 random.one_in(2) ? 0x00 : 0xff));
                break;
            case 4:
                if (random.one_in(4))
                    truncate_at_ = random.below(size) + 1;
                [[fallthrough]];
            default: // the start of a table has its counts and offsets
                for (int i = 0; i < 3; ++i)
                    change(table.offset + random.below(random.one_in(2) ? std::min<std::size_t>(
                                                                              table.length, 200)
                                                                        : table.length),
                           {static_cast<std::uint8_t>(random.next())});
            }
        }
        if (truncate_at_ > 0) {
            tail_.resize(size - truncate_at_);
            read(truncate_at_, tail_);
            ASSERT_EQ(ftruncate(fd_, static_cast<off_t>(truncate_at_)), 0);
        }
    }

    void repair() {
        if (truncate_at_ > 0)
            write(truncate_at_, tail_);
        truncate_at_ = 0;
        for (const auto &[offset, bytes] : std::views::reverse(changes_))
            write(offset, bytes);
        changes_.clear();
    }

    fs::path path;
    std::size_t size = 0;

  private:
    struct Table {
        std::size_t entry, offset, length;
    };
    struct Change {
        std::size_t offset;
        std::vector<std::uint8_t> bytes;
    };

    std::size_t number(std::size_t at, int bytes) const {
        std::size_t value = 0;
        for (int i = 0; i < bytes; ++i)
            value = value << 8 | (at + static_cast<std::size_t>(i) < head_.size()
                                      ? head_[at + static_cast<std::size_t>(i)]
                                      : 0);
        return value;
    }
    void read(std::size_t offset, std::vector<std::uint8_t> &bytes) const {
        const auto count = pread(fd_, bytes.data(), bytes.size(), static_cast<off_t>(offset));
        bytes.resize(static_cast<std::size_t>(std::max<ssize_t>(count, 0)));
    }
    void write(std::size_t offset, const std::vector<std::uint8_t> &bytes) const {
        ASSERT_EQ(pwrite(fd_, bytes.data(), bytes.size(), static_cast<off_t>(offset)),
                  static_cast<ssize_t>(bytes.size()));
    }
    void change(std::size_t offset, std::vector<std::uint8_t> bytes) {
        if (offset >= size)
            return;
        bytes.resize(std::min(bytes.size(), size - offset));
        std::vector<std::uint8_t> before(bytes.size());
        read(offset, before);
        write(offset, bytes);
        changes_.push_back({offset, std::move(before)});
    }

    int fd_ = -1;
    std::vector<std::uint8_t> head_, tail_;
    std::vector<Table> tables_;
    std::vector<Change> changes_;
    std::size_t truncate_at_ = 0;
};

class Folder {
  public:
    Folder() {
        std::string name = (fs::temp_directory_path() / "minnow-fuzz-XXXXXX").string();
        path = mkdtemp(name.data());
    }
    ~Folder() {
        std::error_code ignored;
        fs::remove_all(path, ignored);
    }
    Folder(const Folder &) = delete;
    Folder &operator=(const Folder &) = delete;
    fs::path path;
};

std::vector<fs::path> fonts_to_break() {
    std::vector<fs::path> result;
    FontFinder finder;
    const auto add = [&](std::string_view family, std::string_view language, bool italic) {
        const auto found =
            finder.match({.family = family, .language = language, .weight = 400, .italic = italic});
        if (!found.empty() &&
            std::ranges::find(result, fs::path(found.front().path)) == result.end())
            result.emplace_back(found.front().path);
    };
    add("Noto Sans", "", false);
    add("Noto Sans Arabic", "ar", false);
    add("Noto Sans Devanagari", "hi", false);
    add("Adwaita Sans", "", true); // a variable font
    add("Noto Sans CJK SC", "zh-cn", false);
    add("emoji", "und-zsye", false);
    if (const char *folder = std::getenv("MINNOW_FUZZ_FONTS"); folder != nullptr) {
        std::vector<fs::path> more;
        for (const auto &file : fs::directory_iterator(folder))
            if (file.is_regular_file() && file.file_size() > 0)
                more.push_back(file.path());
        std::ranges::sort(more);
        result.insert(result.end(), more.begin(), more.end());
    }
    return result;
}

void use_font(const std::shared_ptr<FontFile> &file, Random &random) {
    const auto font = std::make_shared<const Font>(
        file, random.one_in(10) ? random.between(100, 1024) : random.between(1, 48));
    const auto &metrics = font->metrics();
    for (const float value :
         {metrics.ascent, metrics.descent, metrics.gap, metrics.space, metrics.underline,
          metrics.underline_size, metrics.strikethrough, metrics.strikethrough_size})
        ASSERT_TRUE(std::isfinite(value));
    ASSERT_GT(metrics.ascent + metrics.descent, 0);

    // Text the font has letters for, and some that it lacks.
    std::string text;
    std::vector<char32_t> characters;
    std::vector<std::uint32_t> offsets;
    const std::unique_ptr<hb_set_t, decltype(&hb_set_destroy)> set(hb_set_create(), hb_set_destroy);
    hb_face_collect_unicodes(file->face(), set.get());
    hb_codepoint_t c = static_cast<hb_codepoint_t>(random.below(0x3000));
    for (int i = 0; i < 24; ++i) {
        if (random.one_in(4))
            c = static_cast<hb_codepoint_t>(random.below(random.one_in(2) ? 0x20000 : 0x700));
        if (hb_set_next(set.get(), &c) == 0)
            c = 'a' + static_cast<hb_codepoint_t>(i);
        offsets.push_back(static_cast<std::uint32_t>(text.size()));
        characters.push_back(c);
        append(text, c);
    }
    offsets.push_back(static_cast<std::uint32_t>(text.size()));

    FontBook book;
    Shaper shaper(book);
    TextStyle style;
    style.font = font;
    style.size = font->size();
    style.spacing = random.one_in(4) ? 2 : 0;
    const auto run = shaper.shape_simple(text, characters, offsets, style, random.one_in(3));
    ASSERT_TRUE(std::isfinite(run->width));
    ASSERT_GE(run->ascent, 0);
    ASSERT_GE(run->descent, 0);
    GlyphCache cache;
    for (const auto &glyph : run->glyphs) {
        ASSERT_LT(glyph.cluster, text.size());
        ASSERT_TRUE(std::isfinite(glyph.advance)) << glyph.id;
        const auto *drawn = cache.find(font, glyph.id, static_cast<unsigned>(random.below(4)),
                                       {200, 200, 200, 255});
        ASSERT_NE(drawn, nullptr);
        ASSERT_GE(drawn->image.stride, drawn->image.width);
    }
    for (int i = 0; i < 4; ++i)
        cache.find(font,
                   static_cast<std::uint32_t>(random.below(random.one_in(4) ? 1 << 24 : 4000)),
                   static_cast<unsigned>(random.below(4)), {200, 200, 200, 255});
    cache.finish_drawing(0);
    if (random.one_in(4)) {
        font->rest();
        file->rest();
        cache.shrink();
        ASSERT_EQ(shaper.shape_simple(text, characters, offsets, style, false)->right_to_left,
                  false);
    }
}

TEST(Fuzz, Fonts) {
    const Folder folder;
    std::vector<std::unique_ptr<BrokenFont>> fonts;
    for (const auto &path : fonts_to_break())
        fonts.push_back(std::make_unique<BrokenFont>(
            path, folder.path / (std::to_string(fonts.size()) + ".font")));
    ASSERT_FALSE(fonts.empty());
    auto slowest = 0ms;
    std::uint64_t slowest_seed = 0;
    std::size_t opened = 0, rounds = 0;
    run_rounds(120, [&](Random &random) {
        const auto start = std::chrono::steady_clock::now();
        auto &broken = *fonts[random.below(fonts.size())];
        if (!random.one_in(50))
            broken.damage(random);
        FontSource source;
        source.path = broken.path;
        source.index = random.one_in(10) ? static_cast<std::uint32_t>(random.below(20)) : 0;
        source.instance = random.one_in(4) ? static_cast<std::uint32_t>(random.below(12)) : 0;
        if (random.one_in(4))
            source.variations.push_back({HB_OT_TAG_VAR_AXIS_WEIGHT, any_number(random, 100, 900)});
        source.embolden = random.one_in(8);
        source.slant = random.one_in(8) ? 0.2F : 0;
        source.colored = random.one_in(2);
        ++rounds;
        if (const auto file = FontFile::open(source)) {
            ++opened;
            ASSERT_NO_FATAL_FAILURE(use_font(file, random));
        }
        broken.repair();
        const auto took = std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::steady_clock::now() - start);
        if (took > slowest) {
            slowest = took;
            slowest_seed = round_seed;
        }
    });
    if (std::getenv("MINNOW_FUZZ_SECONDS") != nullptr)
        std::printf("%zu of %zu fonts could be opened, seed %llu was slowest with %lld ms\n",
                    opened, rounds, static_cast<unsigned long long>(slowest_seed),
                    static_cast<long long>(slowest.count()));
}

// Also useful with a release build: how long the worst texts take.
TEST(Fuzz, DISABLED_Times) {
    auto engine = Engine::create();
    ASSERT_TRUE(engine);
    const auto took = [&](const std::string &text, const Options &options) {
        double best = 1e9;
        for (int i = 0; i < 3; ++i) {
            const auto start = std::chrono::steady_clock::now();
            const auto layout = (*engine)->layout(text, {}, options);
            best = std::min(best, std::chrono::duration<double, std::milli>(
                                      std::chrono::steady_clock::now() - start)
                                      .count());
        }
        return best;
    };
    struct Case {
        std::string name;
        std::function<char32_t(std::size_t)> at;
    };
    std::vector<Case> cases;
    for (const auto &pool : pools)
        cases.push_back({"from " + std::to_string(pool.first), [pool](std::size_t i) {
                             return pool.first +
                                    static_cast<char32_t>(i * 7919 % (pool.last - pool.first + 1));
                         }});
    cases.push_back({"family emoji", [](std::size_t i) { return i % 2 == 0 ? 0x1f468 : 0x200d; }});
    cases.push_back({"open brackets", [](std::size_t) { return U'('; }});
    cases.push_back({"isolates", [](std::size_t) { return char32_t{0x2067}; }});
    cases.push_back({"Arabic and Latin", [](std::size_t i) { return i % 2 == 0 ? 0x645 : 'a'; }});
    cases.push_back({"mark after mark", [](std::size_t i) { return i == 0 ? U'a' : 0x301; }});
    for (const auto &[name, at] : cases)
        for (const auto wrap : {Wrap::none, Wrap::word}) {
            Options options;
            options.max_width = 200;
            options.wrap = wrap;
            options.shorten = Shorten::middle;
            std::array<double, 3> times{};
            for (std::size_t step = 0; step < times.size(); ++step) {
                std::string text;
                const auto size = std::array<std::size_t, 3>{4096, 32768, 262144}[step];
                for (std::size_t i = 0; text.size() < size; ++i)
                    append(text, at(i));
                times[step] = took(text, options);
            }
            const bool bad = times[0] > 20 || times[2] > std::max(times[1], 0.5) * 8 * 3;
            std::printf("%s%-20s %-5s 4 KiB %8.2f ms   32 KiB %8.2f ms   256 KiB %8.2f ms\n",
                        bad ? "SLOW " : "     ", name.c_str(), wrap == Wrap::none ? "none" : "word",
                        times[0], times[1], times[2]);
        }
}

std::unique_ptr<FinishedLayout> lay_out(Engine &engine, std::string_view text,
                                        const Options &options = {}, const Style &style = {}) {
    return std::unique_ptr<FinishedLayout>(
        static_cast<FinishedLayout *>(engine.layout(text, style, options).release()));
}

// Problems that were found this way once.

TEST(Found, HugeWidthsKeepPlacesExact) {
    const auto engine = std::move(*Engine::create());
    for (const float width : {1e9F, 1e38F, infinite}) {
        Options options;
        options.max_width = width;
        options.align = Align::right;
        const auto layout = lay_out(*engine, "some text", options);
        EXPECT_EQ(layout->caret(0).x, 0) << width;
        EXPECT_FLOAT_EQ(layout->caret(9).x, layout->width()) << width;
    }
}

TEST(Found, LeftReachesAllOfTheLineBefore) {
    const auto engine = std::move(*Engine::create());
    const std::string text = "abc אבגדהוזחטיכלמנס";
    Options options;
    options.max_width = 60;
    options.wrap = Wrap::anywhere;
    const auto layout = lay_out(*engine, text, options);
    ASSERT_GE(layout->lines(), 2);
    ASSERT_GT(layout->lines_[1].begin, 6U);
    std::set<std::size_t> seen;
    for (std::size_t at = layout->lines_[1].begin; seen.insert(at).second;)
        at = layout->moved(at, Layout::Move::left);
    for (const auto stop : expected_stops(*layout, layout->lines_[0]))
        EXPECT_TRUE(seen.contains(stop)) << stop << describe(*layout);
}

TEST(Found, LetterSpacingAtTheEdgeHoldsNoCaret) {
    const auto engine = std::move(*Engine::create());
    Style style;
    style.letter_spacing = 6;
    const std::string text = "\x01\u0308אבג";
    const auto layout = lay_out(*engine, text, {}, style);
    ASSERT_EQ(layout->lines_[0].level, 1);
    for (const auto stop : expected_stops(*layout, layout->lines_[0])) {
        EXPECT_GE(layout->caret(stop).x, 0) << describe(*layout);
        EXPECT_LE(layout->caret(stop).x, layout->width()) << describe(*layout);
    }
}

// Glyphs become huge in fonts that claim to have only a few units per em.
TEST(Found, GlyphsOfBrokenFontsStaySmall) {
    std::ifstream file(FONTS "/colr-gradient-alpha.ttf", std::ios::binary);
    std::string data(std::istreambuf_iterator<char>(file), {});
    const auto entry = data.find("head", 12);
    ASSERT_LT(entry, 300U);
    std::size_t head = 0;
    for (std::size_t i = 8; i < 12; ++i)
        head = head << 8 | static_cast<unsigned char>(data[entry + i]);
    ASSERT_LT(head + 20, data.size());
    const Folder folder;
    const auto width = [&](int units, float size) {
        data[head + 18] = static_cast<char>(units >> 8);
        data[head + 19] = static_cast<char>(units & 255);
        FontSource source;
        source.path = folder.path / (std::to_string(units) + ".ttf");
        source.colored = true;
        std::ofstream(source.path, std::ios::binary) << data;
        const auto font = std::make_shared<const Font>(FontFile::open(source), size);
        hb_codepoint_t glyph = 0;
        while (hb_ot_color_glyph_has_paint(font->file()->face(), glyph) == 0 && glyph < 100)
            ++glyph;
        GlyphCache cache;
        return cache.find(font, glyph, 0, {})->image.width;
    };
    EXPECT_GT(width(1000, 13), 0);
    EXPECT_EQ(width(16, 13), 0) << "wider than any letter";
    EXPECT_EQ(width(128, 500), 0) << "too many pixels in all";
}

// Drawing leaves out letters whose place is far away, so ink has to stay near it.
TEST(Found, GlyphsOfBrokenFontsStayNear) {
    std::ifstream file(FONTS "/colr-gradient-alpha.ttf", std::ios::binary);
    std::string data(std::istreambuf_iterator<char>(file), {});
    const auto table = [&](const char *name) {
        const auto entry = data.find(name, 12);
        std::size_t place = 0;
        for (std::size_t i = 8; i < 12; ++i)
            place = place << 8 | static_cast<unsigned char>(data.at(entry + i));
        return place;
    };
    const Folder folder;
    const auto width = [&](int units, int bearing) {
        data.at(table("head") + 18) = static_cast<char>(units >> 8);
        data.at(table("head") + 19) = static_cast<char>(units & 0xff);
        // The space to the left of glyph 5, the only one with an outline.
        data.at(table("hmtx") + 12) = static_cast<char>(bearing >> 8);
        data.at(table("hmtx") + 13) = static_cast<char>(bearing & 0xff);
        FontSource source;
        source.path = folder.path / std::format("{}-{}.ttf", units, bearing);
        std::ofstream(source.path, std::ios::binary) << data;
        const auto font = std::make_shared<const Font>(FontFile::open(source), 13);
        GlyphCache cache;
        return cache.find(font, 5, 0, {})->image.width;
    };
    EXPECT_GT(width(256, 0), 0);
    EXPECT_GT(width(256, 300), 0);
    EXPECT_EQ(width(256, 0x7d00), 0) << "far to the right";
    EXPECT_EQ(width(256, 0x8300), 0) << "far to the left";
}

std::vector<pid_t> children() {
    std::ifstream file("/proc/self/task/" + std::to_string(gettid()) + "/children");
    std::vector<pid_t> result;
    for (pid_t child = 0; file >> child;)
        result.push_back(child);
    return result;
}

std::size_t open_files() {
    return static_cast<std::size_t>(std::ranges::distance(fs::directory_iterator("/proc/self/fd")));
}

// Checks that a finder leaves no process and no file behind.
class Finder : public testing::Test {
  protected:
    void SetUp() override {
        ASSERT_TRUE(children().empty());
        files_ = open_files();
    }
    void TearDown() override {
        EXPECT_TRUE(children().empty());
        EXPECT_EQ(waitpid(-1, nullptr, WNOHANG), -1);
        EXPECT_EQ(open_files(), files_);
    }

    // Makes Fontconfig see only the fonts in a folder.
    static void use_only(const Folder &folder) {
        std::ofstream(folder.path / "fonts.conf")
            << "<?xml version=\"1.0\"?><!DOCTYPE fontconfig SYSTEM \"fonts.dtd\"><fontconfig><dir>"
            << (folder.path / "fonts").string() << "</dir><cachedir>"
            << (folder.path / "cache").string() << "</cachedir></fontconfig>";
        fs::create_directories(folder.path / "fonts");
        setenv("FONTCONFIG_FILE", (folder.path / "fonts.conf").c_str(), 1);
    }

  private:
    std::size_t files_ = 0;
};

TEST_F(Finder, SurvivesTheEndOfItsChild) {
    FontFinder finder;
    const auto expected = finder.match({.family = "sans-serif", .language = {}});
    ASSERT_FALSE(expected.empty());
    for (int i = 0; i < 20; ++i) {
        ASSERT_EQ(children().size(), 1U);
        kill(children().front(), SIGKILL);
        // One failed question starts a new child for the same question.
        EXPECT_EQ(finder.match({.family = "sans-serif", .language = {}}), expected);
    }
}

TEST_F(Finder, SurvivesTheEndOfItsChildDuringAQuestion) {
    FontFinder finder;
    Random random(7);
    for (int i = 0; i < 40; ++i) {
        finder.match({.family = "sans-serif", .language = {}});
        const auto child = children().front();
        std::thread killer([&] {
            std::this_thread::sleep_for(std::chrono::microseconds(random.below(3000)));
            kill(child, SIGKILL);
        });
        const auto answer = finder.cover({.family = "sans-serif", .language = "ar"}, 0x645);
        killer.join();
        ASSERT_FALSE(answer.ranges.empty());
        finder.close();
    }
}

TEST_F(Finder, GivesUpOnAChildThatHangs) {
    FontFinder finder(200);
    ASSERT_FALSE(finder.match({.family = "sans-serif", .language = {}}).empty());
    kill(children().front(), SIGSTOP);
    const auto start = std::chrono::steady_clock::now();
    EXPECT_TRUE(finder.match({.family = "sans-serif", .language = {}}).empty());
    EXPECT_GE(std::chrono::steady_clock::now() - start, 199ms);
    EXPECT_TRUE(finder.busy());
}

// A network drive whose server is gone: it is there, but no question about its files
// gets an answer. Only a process without other threads can create one, and it is not
// possible everywhere.
class DeadDrive {
  public:
    explicit DeadDrive(fs::path folder) : folder_(std::move(folder)) {
        const auto user = getuid(), group = getgid();
        if (unshare(CLONE_NEWUSER | CLONE_NEWNS) != 0)
            return;
        std::ofstream("/proc/self/setgroups") << "deny";
        std::ofstream("/proc/self/uid_map") << std::format("0 {} 1", user);
        std::ofstream("/proc/self/gid_map") << std::format("0 {} 1", group);
        socket_ = open("/dev/fuse", O_RDWR | O_CLOEXEC);
        const auto options = std::format("fd={},rootmode=40000,user_id=0,group_id=0", socket_);
        if (socket_ < 0 ||
            mount("dead", folder_.c_str(), "fuse", MS_NOSUID | MS_NODEV, options.c_str()) != 0)
            return;
        mounted_ = true;
        server_ = std::thread([this] { serve(); });
    }
    ~DeadDrive() {
        give_up();
        if (server_.joinable())
            server_.join();
        if (socket_ >= 0)
            ::close(socket_);
    }
    DeadDrive(const DeadDrive &) = delete;
    DeadDrive &operator=(const DeadDrive &) = delete;

    explicit operator bool() const { return mounted_; }
    // The kernel holds whoever asked, and not even SIGKILL ends that process.
    void wait_until_asked() const { asked_.wait(false); }
    // Everybody who waits gets an error.
    void give_up() {
        if (std::exchange(mounted_, false))
            umount2(folder_.c_str(), MNT_FORCE | MNT_DETACH);
    }

  private:
    void serve() {
        std::vector<char> data(FUSE_MIN_READ_BUFFER + (1U << 20));
        while (true) {
            const auto size = read(socket_, data.data(), data.size());
            if (size < 0 && (errno == EINTR || errno == ENOENT))
                continue;
            if (size < static_cast<ssize_t>(sizeof(fuse_in_header)))
                return;
            fuse_in_header request{};
            std::memcpy(&request, data.data(), sizeof request);
            if (request.opcode != FUSE_INIT) {
                asked_ = true;
                asked_.notify_all();
                continue;
            }
            struct {
                fuse_out_header header{};
                fuse_init_out body{};
            } answer;
            answer.header.len = sizeof answer;
            answer.header.unique = request.unique;
            answer.body.major = FUSE_KERNEL_VERSION;
            answer.body.minor = 31;
            answer.body.max_write = 4096;
            [[maybe_unused]] const auto written = write(socket_, &answer, sizeof answer);
        }
    }

    fs::path folder_;
    int socket_ = -1;
    bool mounted_ = false;
    std::atomic<bool> asked_ = false;
    std::thread server_;
};

// Runs a test in a process of its own, which may do what would disturb the others.
// False if it was not possible.
bool in_own_process(const std::function<bool()> &test) {
    const auto child = fork();
    if (child == 0) {
        const bool possible = test();
        std::fflush(stdout);
        _exit(testing::Test::HasFailure() ? 1 : possible ? 0 : 77);
    }
    int status = 0;
    waitpid(child, &status, 0);
    EXPECT_TRUE(WIFEXITED(status)) << "signal " << WTERMSIG(status);
    if (WIFEXITED(status) && WEXITSTATUS(status) == 77)
        return false;
    EXPECT_EQ(WEXITSTATUS(status), 0);
    return true;
}

TEST_F(Finder, DoesNotWaitForAChildThatCannotBeKilled) {
    const Folder folder;
    use_only(folder);
    const bool possible = in_own_process([&] {
        DeadDrive drive(folder.path / "fonts");
        if (!drive)
            return false;
        std::atomic<bool> done = false, helped = false;
        std::thread helper([&] {
            for (int i = 0; i < 200 && !done; ++i)
                std::this_thread::sleep_for(100ms);
            if (!done) {
                helped = true;
                drive.give_up();
            }
        });
        FontFinder finder(20);
        EXPECT_TRUE(finder.match({.family = "sans-serif", .language = {}}).empty());
        EXPECT_TRUE(finder.busy());
        drive.wait_until_asked();
        const auto child = children();
        EXPECT_EQ(child.size(), 1U);
        finder.close();
        EXPECT_FALSE(helped) << "it waited until the drive was gone";
        // Another child would only get stuck as well.
        finder.set_timeout(1'000'000'000);
        for (int i = 0; i < 100 && !helped; ++i) {
            EXPECT_TRUE(finder.match({.family = "serif", .language = {}}).empty());
            EXPECT_TRUE(finder.busy());
            finder.rest();
            EXPECT_EQ(children(), child);
        }
        done = true;
        helper.join();
        drive.give_up();
        while (finder.busy())
            finder.match({.family = "serif", .language = {}});
        EXPECT_NE(children(), child);
        finder.close();
        EXPECT_TRUE(children().empty());
        return true;
    });
    unsetenv("FONTCONFIG_FILE");
    if (!possible)
        GTEST_SKIP() << "no FUSE, or no user namespaces";
}

TEST_F(Finder, AnswersAsSoonAsItsChildGoesOn) {
    FontFinder finder;
    const auto expected = finder.match({.family = "sans-serif", .language = {}});
    const auto other = finder.match({.family = "monospace", .language = {}});
    ASSERT_NE(expected, other);
    const auto child = children().front();
    // The late answer may be for this question or for another one.
    for (const auto &[first, answer] : {std::pair("sans-serif", expected), {"monospace", other}}) {
        kill(child, SIGSTOP);
        finder.set_timeout(20);
        EXPECT_TRUE(finder.match({.family = first, .language = {}}).empty());
        EXPECT_TRUE(finder.busy());
        finder.set_timeout(1'000'000'000);
        for (int i = 0; i < 100; ++i) {
            EXPECT_TRUE(finder.cover({.family = "serif", .language = {}}, U'a').ranges.empty());
            EXPECT_TRUE(finder.busy()) << "it must not wait again";
        }
        finder.rest();
        EXPECT_EQ(children(), std::vector{child}) << "its work would be lost";
        kill(child, SIGCONT);
        std::vector<FontSource> found;
        while (found.empty())
            found = finder.match({.family = "monospace", .language = {}});
        EXPECT_EQ(found, other);
        EXPECT_FALSE(finder.busy());
        EXPECT_EQ(finder.match({.family = "sans-serif", .language = {}}), expected);
    }
    finder.rest();
    EXPECT_TRUE(children().empty());
}

TEST_F(Finder, ItsChildStaysWhileQuestionsKeepComing) {
    FontFinder finder;
    const auto ask = [&] { return finder.match({.family = "serif", .language = {}}); };
    ask();
    finder.pause();
    EXPECT_TRUE(children().empty()) << "most need it only once";
    // Unless this test was held up for two seconds, the second question comes soon.
    std::vector<pid_t> child;
    while (child.empty()) {
        ask();
        finder.pause();
        child = children();
    }
    while (!children().empty()) {
        EXPECT_EQ(children(), child);
        std::this_thread::sleep_for(50ms);
        finder.pause();
    }
    ask();
    ask();
    finder.rest();
    EXPECT_TRUE(children().empty()) << "quiet times end it at once";
}

// As with a font folder on a network drive that is gone.
TEST_F(Finder, TextsDoNotWaitForAChildThatHangs) {
    auto created = Engine::create();
    ASSERT_TRUE(created);
    auto &engine = **created;
    const std::string text = "ab \u0e01 \u0915 \u4e2d \U0001F600";
    const Style bold{.family = "monospace", .weight = 700};
    std::vector<float> expected;
    {
        auto other = std::move(*Engine::create());
        for (const auto &style : {Style{}, bold})
            expected.push_back(other->layout(text, style, {})->width());
    }
    const auto child = children().front();
    kill(child, SIGSTOP);
    TestCanvas canvas(200, 40);
    const auto start = std::chrono::steady_clock::now();
    for (int i = 0; i < 20; ++i)
        for (const auto &style : {Style{}, bold}) {
            const auto layout = engine.layout(text, style, {});
            EXPECT_GT(layout->width(), 0);
            layout->draw(canvas, {0, 0}, {255, 255, 255, 255});
        }
    EXPECT_LT(std::chrono::steady_clock::now() - start, 30s) << "it takes 2 s at the first text";
    EXPECT_EQ(children(), std::vector{child});
    kill(child, SIGCONT);
    // The right fonts come with the next texts.
    for (std::size_t i = 0; i < expected.size(); ++i)
        while (engine.layout(text, i == 0 ? Style{} : bold, {})->width() != expected[i])
            std::this_thread::sleep_for(1ms);
    engine.shrink();
    EXPECT_TRUE(children().empty());
}

TEST_F(Finder, TellsWhenALateAnswerIsThere) {
    const auto loop = std::move(*Loop::create());
    auto engine = std::move(*Engine::create());
    const std::string text = "ab \u0e01 \u0915 \u4e2d";
    const Style bold{.family = "monospace", .weight = 700};
    const float expected = (*Engine::create())->layout(text, bold, {})->width();
    int called = 0;
    engine->on_outdated(*loop, [&] { ++called; });
    // The answer is noticed by the loop, or by a text with another question.
    for (const bool by_loop : {true, false}) {
        called = 0;
        engine->fonts_changed();
        engine->layout("ab", {}, {});
        const auto child = children().at(0);
        kill(child, SIGSTOP);
        ASSERT_NE(engine->layout(text, bold, {})->width(), expected);
        engine->layout(text, {}, {});
        loop->turn(20ms);
        EXPECT_EQ(called, 0) << "nothing has changed yet";
        kill(child, SIGCONT);
        while (called == 0) {
            if (!by_loop)
                engine->layout(text, {}, {});
            loop->turn(by_loop ? 100ms : 0s);
        }
        EXPECT_EQ(engine->layout(text, bold, {})->width(), expected);
        engine->layout(text, {}, {});
        loop->turn(0s);
        loop->turn(0s);
        EXPECT_EQ(called, 1) << "once is enough";
        EXPECT_EQ(children(), std::vector{child}) << "its work was not lost";
    }

    // A question without an answer must not keep the loop busy.
    engine->fonts_changed();
    engine->layout("ab", {}, {});
    const auto child = children().at(0);
    kill(child, SIGSTOP);
    engine->layout(text, bold, {});
    called = 0;
    kill(child, SIGKILL);
    while (!children().empty())
        loop->turn(20s);
    loop->turn(0s);
    EXPECT_EQ(called, 0);

    engine->layout(text, bold, {});
    kill(children().at(0), SIGSTOP);
    engine->layout("\u0645", bold, {});
    const auto layout = engine->layout("x", {}, {});
    engine.reset();
    kill(children().at(0), SIGKILL);
    loop->turn(0s);
    EXPECT_EQ(called, 0) << "the engine is gone";
}

TEST_F(Finder, ForgetsStylesThatAreNotUsed) {
    FontBook book;
    for (int weight = 1; weight <= 40; ++weight)
        book.family("sans-serif", weight * 10, false);
    book.shrink();
    book.family("sans-serif", 400, false);
    EXPECT_TRUE(children().empty()) << "a style in use was forgotten";
    book.shrink();
    book.family("sans-serif", 400, false);
    EXPECT_TRUE(children().empty()) << "a style in use was forgotten";
    book.family("sans-serif", 10, false);
    EXPECT_FALSE(children().empty()) << "a style from long ago is still known";
}

TEST_F(Finder, AnswersThousandsOfQuestions) {
    FontFinder finder;
    Random random(3);
    for (int i = 0; i < 400; ++i) {
        const auto family = i % 2 == 0 ? "sans-serif" : "serif";
        if (i % 4 == 0) {
            const auto c = static_cast<char32_t>(random.below(0x120000));
            const auto answer = finder.cover({.family = family, .language = "de"}, c);
            const auto shown = std::min(c, char32_t{0x10ffff});
            ASSERT_TRUE(std::ranges::any_of(answer.ranges, [&](const FontRange &range) {
                return range.begin <= shown && shown < range.end;
            })) << static_cast<std::uint32_t>(c);
        } else {
            ASSERT_FALSE(finder.match({.family = family, .language = {}}).empty());
        }
    }
}

TEST_F(Finder, ReportsMissingFonts) {
    const Folder folder;
    use_only(folder);
    const auto engine = Engine::create();
    unsetenv("FONTCONFIG_FILE");
    ASSERT_FALSE(engine);
    EXPECT_NE(engine.error().message.find("No fonts were found"), std::string::npos);
}

TEST_F(Finder, SurvivesFontsThatVanish) {
    std::vector<std::string> paths;
    {
        FontFinder finder;
        for (const char *family : {"sans-serif", "serif", "monospace"})
            for (const auto &source : finder.match({.family = family, .language = {}}))
                paths.push_back(source.path);
    }
    const Folder folder;
    use_only(folder);
    for (const auto &path : paths)
        fs::copy_file(path, folder.path / "fonts" / fs::path(path).filename(),
                      fs::copy_options::overwrite_existing);
    const std::string text = "Some text, أيضا, 漢字 and a bit more";
    Options options;
    options.max_width = 90;
    TestCanvas canvas(160, 40);
    for (const bool search_first : {false, true}) {
        auto engine = Engine::create();
        ASSERT_TRUE(engine) << engine.error().message;
        const auto held = (*engine)->layout(text, {}, options);
        Style other;
        other.weight = 700;
        if (search_first)
            (*engine)->layout("x", other, options);
        (*engine)->shrink();
        fs::rename(folder.path / "fonts", folder.path / "gone");
        std::vector<Span> spans(2);
        spans[0] = {4, 12, other, {}, false};
        spans[1] = {10, text.size(), other, {}, false};
        spans[1].style.family = "monospace";
        for (int i = 0; i < 3; ++i) {
            held->draw(canvas, {0, 0}, {255, 255, 255, 255});
            const auto layout = (*engine)->layout(text, {}, options, spans);
            EXPECT_GE(layout->lines(), 1);
            layout->draw(canvas, {0, 0}, {255, 255, 255, 255});
            Style large = other;
            large.size = 40;
            (*engine)->layout(text, large, options, spans)->draw(canvas, {0, 0}, {255, 0, 0, 255});
            (*engine)->shrink();
        }
        (*engine)->fonts_changed();
        const auto nothing = (*engine)->layout(text, other, options, spans);
        EXPECT_GT(nothing->height(), 0);
        nothing->draw(canvas, {0, 0}, {255, 255, 255, 255});
        EXPECT_LE(nothing->moved(3, Layout::Move::right), text.size());
        fs::rename(folder.path / "gone", folder.path / "fonts");
        (*engine)->fonts_changed();
        EXPECT_GT((*engine)->layout(text, {}, {}, {})->width(), 0);
    }
    unsetenv("FONTCONFIG_FILE");
}

// Like cp onto a font that exists. A package manager renames a new file instead.
TEST_F(Finder, FontsCanBeOverwritten) {
    std::array<fs::path, 2> originals;
    {
        FontFinder finder;
        originals = {finder.match({.family = "sans-serif", .language = {}}).at(0).path,
                     finder.match({.family = "monospace", .language = {}}).at(0).path};
    }
    ASSERT_NE(originals[0], originals[1]);
    const Folder folder;
    use_only(folder);
    const auto font = folder.path / "fonts" / "font.ttf";
    fs::copy_file(originals[0], font);
    fs::permissions(font, fs::perms::owner_all);
    const std::string text = "Clock 10:31";
    const auto copy = [&](const fs::path &from, std::uintmax_t size) {
        std::ifstream input(from, std::ios::binary);
        std::string bytes((std::istreambuf_iterator<char>(input)), {});
        bytes.resize(std::min<std::uintmax_t>(bytes.size(), size));
        std::ofstream(font, std::ios::binary) << bytes; // cuts the file off first
        // Files are looked at once for each step of this clock.
        for (const auto now = coarse_time(); coarse_time() == now;)
            std::this_thread::sleep_for(1ms);
    };
    const auto draw = [](Layout &layout) {
        TestCanvas canvas(200, 40);
        layout.draw(canvas, {0, 0}, {255, 255, 255, 255});
        return canvas.pixels;
    };
    for (const bool rested : {false, true}) {
        auto created = Engine::create();
        ASSERT_TRUE(created) << created.error().message;
        auto &engine = **created;
        const auto before = engine.layout(text, {}, {});
        const auto width = before->width();
        ASSERT_GT(width, 0);
        const auto picture = draw(*before);
        for (const std::uintmax_t size : {std::uintmax_t{0}, std::uintmax_t{5000}}) {
            if (rested)
                for (int i = 0; i < 3; ++i)
                    engine.shrink();
            copy(originals[0], size);
            draw(*engine.layout("Then something else: xyz", {}, {}));
            draw(*engine.layout(text, {.size = 40}, {}));
            draw(*before);
            copy(originals[0], ~std::uintmax_t{0});
            const auto after = engine.layout(text, {}, {});
            EXPECT_EQ(after->width(), width);
            EXPECT_EQ(draw(*after), picture);
        }
        copy(originals[1], ~std::uintmax_t{0});
        const auto other = engine.layout(text, {}, {});
        EXPECT_GT(other->width(), 0);
        EXPECT_NE(draw(*other), picture) << "it still shows the old font";
        draw(*before);
        copy(originals[0], ~std::uintmax_t{0});
        EXPECT_EQ(engine.layout(text, {}, {})->width(), width);
    }
    unsetenv("FONTCONFIG_FILE");
}

// Installing fonts makes Fontconfig slow, and writes to them at the same time.
TEST_F(Finder, FontsCanChangeDuringAQuestion) {
    std::array<fs::path, 2> originals;
    {
        FontFinder finder;
        originals = {finder.match({.family = "sans-serif", .language = {}}).at(0).path,
                     finder.match({.family = "monospace", .language = {}}).at(0).path};
    }
    const Folder folder;
    use_only(folder);
    const auto font = folder.path / "fonts" / "font.ttf";
    const auto write = [&](std::size_t place, std::uintmax_t size) {
        std::ifstream input(originals.at(place), std::ios::binary);
        std::string bytes((std::istreambuf_iterator<char>(input)), {});
        bytes.resize(std::min<std::uintmax_t>(bytes.size(), size));
        std::ofstream(font, std::ios::binary) << bytes;
    };
    const std::string text = "Clock \u0e01 10:31";
    write(1, ~std::uintmax_t{0});
    const float expected = (*Engine::create())->layout(text, {}, {})->width();
    for (const std::uintmax_t size : {~std::uintmax_t{0}, std::uintmax_t{0}}) {
        write(0, ~std::uintmax_t{0});
        auto created = Engine::create();
        ASSERT_TRUE(created) << created.error().message;
        EXPECT_NE((*created)->layout("Clock", {}, {})->width(), 0);
        const auto child = children().at(0);
        kill(child, SIGSTOP);
        std::thread writer([&] {
            // Long enough that the text below waits for its answer.
            std::this_thread::sleep_for(100ms);
            write(1, size);
            kill(child, SIGCONT);
        });
        const auto layout = (*created)->layout(text, {}, {});
        writer.join();
        EXPECT_TRUE(size == 0 || layout->width() == expected) << "part of it has the old font";
        TestCanvas canvas(200, 40);
        layout->draw(canvas, {0, 0}, {255, 255, 255, 255});
    }
    unsetenv("FONTCONFIG_FILE");
}

TEST_F(Finder, FontsComeBackWhenFilesCanBeOpenedAgain) {
    rlimit before{};
    ASSERT_EQ(getrlimit(RLIMIT_NOFILE, &before), 0);
    const std::string text = "one أيضا 漢字";
    const Style serif{.family = "serif", .weight = 700};
    auto engine = std::move(*Engine::create());
    const float expected = engine->layout(text, serif, {})->width();
    engine->fonts_changed();
    engine->layout("one", {}, {});
    engine->shrink();
    const auto files = open_files();
    // With some to spare it finds the fonts, but cannot open them.
    for (rlim_t spare = 0; spare < 6; ++spare) {
        rlimit few = before;
        few.rlim_cur = files + spare;
        ASSERT_EQ(setrlimit(RLIMIT_NOFILE, &few), 0);
        engine->layout(text, serif, {});
        setrlimit(RLIMIT_NOFILE, &before);
        EXPECT_EQ(engine->layout(text, serif, {})->width(), expected) << spare;
        engine->fonts_changed();
        engine->layout("one", {}, {});
        engine->shrink();
    }
}

TEST_F(Finder, SurvivesRunningOutOfFiles) {
    rlimit before{};
    ASSERT_EQ(getrlimit(RLIMIT_NOFILE, &before), 0);
    auto engine = Engine::create();
    ASSERT_TRUE(engine);
    (*engine)->shrink();
    const auto files = open_files();
    for (rlim_t spare = 0; spare < 6; ++spare) {
        rlimit few = before;
        few.rlim_cur = files + spare;
        ASSERT_EQ(setrlimit(RLIMIT_NOFILE, &few), 0);
        if (const auto other = Engine::create())
            (*other)->layout("a", {}, {});
        const auto layout = (*engine)->layout("one أيضا 漢字 😀", {}, {});
        EXPECT_GE(layout->lines(), 1);
        TestCanvas canvas(60, 40);
        layout->draw(canvas, {0, 0}, {255, 255, 255, 255});
        (*engine)->fonts_changed();
        setrlimit(RLIMIT_NOFILE, &before);
    }
    (*engine)->fonts_changed();
    EXPECT_GT((*engine)->layout("one", {}, {})->width(), 0);
}

} // namespace
} // namespace minnow::text
