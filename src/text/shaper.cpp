#include "text/shaper.hpp"

#include "text/unicode.hpp"

#include <algorithm>
#include <cmath>
#include <functional>
#include <limits>

#include <hb-ot.h>

namespace minnow::text {

namespace {

bool is_control(char32_t c) {
    return c < 0x20 || (c >= 0x7f && c < 0xa0);
}

// HarfBuzz makes these from an ordinary space if the font does not have them.
bool is_space(char32_t c) {
    return c == ' ' || c == 0xa0 || (c >= 0x2000 && c <= 0x200a) || c == 0x202f || c == 0x205f ||
           c == 0x3000;
}

// Letters of these scripts are joined, so space between them would tear words apart.
bool is_cursive(hb_script_t script) {
    switch (script) {
    case HB_SCRIPT_ADLAM:
    case HB_SCRIPT_ARABIC:
    case HB_SCRIPT_CHORASMIAN:
    case HB_SCRIPT_HANIFI_ROHINGYA:
    case HB_SCRIPT_MANDAIC:
    case HB_SCRIPT_MANICHAEAN:
    case HB_SCRIPT_MONGOLIAN:
    case HB_SCRIPT_NKO:
    case HB_SCRIPT_OLD_UYGHUR:
    case HB_SCRIPT_PHAGS_PA:
    case HB_SCRIPT_PSALTER_PAHLAVI:
    case HB_SCRIPT_SOGDIAN:
    case HB_SCRIPT_SYRIAC:
        return true;
    default:
        return false;
    }
}

// These fill the same square in every font, which always fits into a line.
bool is_ideographic(hb_script_t script) {
    return script == HB_SCRIPT_HAN || script == HB_SCRIPT_HIRAGANA ||
           script == HB_SCRIPT_KATAKANA || script == HB_SCRIPT_HANGUL ||
           script == HB_SCRIPT_BOPOMOFO;
}

bool covers_character(const Font &font, char32_t c) {
    if (font.covers(c) || is_control(c) || is_ignorable(c))
        return true;
    if (is_space(c))
        return font.covers(' ');
    if (c == 0x2011) // a hyphen that does not break
        return font.covers(0x2010);
    // HarfBuzz takes characters such as ü apart if it has to.
    auto *const unicode = hb_unicode_funcs_get_default();
    hb_codepoint_t first = 0, second = 0;
    while (hb_unicode_decompose(unicode, c, &first, &second) != 0) {
        if (second != 0 && !font.covers(second))
            return false;
        if (font.covers(first))
            return true;
        c = first;
    }
    return false;
}

// The first character that the font cannot show, or the size of the cluster.
std::size_t first_missing(const Font &font, std::span<const char32_t> cluster) {
    char32_t before = 0;
    for (std::size_t i = 0; i < cluster.size(); ++i) {
        const auto c = cluster[i];
        hb_codepoint_t together = 0;
        if (before != 0 &&
            hb_unicode_compose(hb_unicode_funcs_get_default(), before, c, &together) != 0 &&
            font.covers(together)) {
            before = together;
            continue;
        }
        if (!covers_character(font, c))
            return i;
        before = c;
    }
    return cluster.size();
}

// Whether a character with all its modifiers should be a colored picture.
bool wants_emoji(std::span<const char32_t> cluster) {
    const auto first = cluster.front();
    if (cluster.size() == 1)
        return has_emoji_presentation(first);
    bool keycap = false, picture = false, joined = false;
    for (const auto c : cluster.subspan(1)) {
        if (c == 0xfe0e) // asks for text
            return false;
        keycap = keycap || c == 0x20e3;
        picture = picture || c == 0xfe0f || (c >= 0x1f3fb && c <= 0x1f3ff);
        joined = joined || c == 0x200d;
    }
    if (first < 0x80)
        return keycap && picture && is_emoji(first);
    return has_emoji_presentation(first) || (picture && is_emoji(first)) ||
           (joined && is_pictographic(first));
}

} // namespace

Shaper::Shaper(FontBook &fonts) : fonts_(fonts), buffer_(hb_buffer_create()) {}

void Shaper::release_memory() noexcept {
    std::vector<hb_script_t>().swap(scripts_);
    buffer_.reset(hb_buffer_create());
}

void Shaper::shrink() noexcept {
    cache_.fill(nullptr);
    release_memory();
}

// Punctuation and marks belong to the script of the text before them. Closing
// brackets belong to the script before their opening ones.
void Shaper::find_scripts(const Paragraph &paragraph) {
    auto *const unicode = hb_unicode_funcs_get_default();
    const auto characters =
        paragraph.characters.subspan(paragraph.begin, paragraph.end - paragraph.begin);
    scripts_.resize(characters.size());
    struct Bracket {
        char32_t closing;
        hb_script_t script;
    };
    std::array<Bracket, 32> brackets{};
    std::size_t open = 0;
    bool japanese = false, korean = false, bopomofo = false;
    auto current = HB_SCRIPT_INVALID;
    std::size_t undecided = 0; // characters at the start without a script
    for (std::size_t i = 0; i < characters.size(); ++i) {
        const auto c = characters[i];
        auto script = hb_unicode_script(unicode, c);
        japanese = japanese || script == HB_SCRIPT_HIRAGANA || script == HB_SCRIPT_KATAKANA;
        korean = korean || script == HB_SCRIPT_HANGUL;
        bopomofo = bopomofo || script == HB_SCRIPT_BOPOMOFO;
        if (script == HB_SCRIPT_COMMON || script == HB_SCRIPT_INHERITED ||
            script == HB_SCRIPT_UNKNOWN) {
            script = current;
            const auto mirrored = hb_unicode_mirroring(unicode, c);
            const auto category = hb_unicode_general_category(unicode, c);
            if (category == HB_UNICODE_GENERAL_CATEGORY_OPEN_PUNCTUATION && mirrored != c) {
                if (open < brackets.size())
                    brackets[open++] = {mirrored, current};
            } else if (category == HB_UNICODE_GENERAL_CATEGORY_CLOSE_PUNCTUATION) {
                for (auto depth = open; depth > 0; --depth)
                    if (brackets[depth - 1].closing == c) {
                        open = depth - 1;
                        if (brackets[open].script != HB_SCRIPT_INVALID)
                            script = brackets[open].script;
                        break;
                    }
            }
        } else if (current == HB_SCRIPT_INVALID) {
            undecided = i;
        }
        if (script != HB_SCRIPT_INVALID && current == HB_SCRIPT_INVALID)
            std::fill_n(scripts_.begin(), undecided, script);
        current = script;
        scripts_[i] = script;
    }
    if (current == HB_SCRIPT_INVALID)
        std::ranges::fill(scripts_, HB_SCRIPT_LATIN);

    const std::string_view user = user_language();
    han_language_ = japanese   ? "ja"
                    : korean   ? "ko"
                    : bopomofo ? "zh-tw"
                    : user.starts_with("zh") || user.starts_with("ja") || user.starts_with("ko")
                        ? user
                        : "zh-cn";
}

std::shared_ptr<const Font> Shaper::choose_font(const TextStyle &style,
                                                std::span<const char32_t> cluster,
                                                hb_script_t script, std::string_view language,
                                                const Font *previous) {
    if (wants_emoji(cluster))
        if (auto emoji = fonts_.emoji(style.size); emoji && emoji->covers(cluster.front()))
            return emoji;
    // Spaces stay in the font of the word before, unless they would be as wide as an emoji.
    if (previous != nullptr && previous != style.font.get() && is_space(cluster.front()) &&
        !previous->file()->source().colored && previous->covers(' '))
        return nullptr;
    const auto missing = first_missing(*style.font, cluster);
    if (missing == cluster.size())
        return style.font;
    auto fallback = fonts_.fallback(*style.family, style.size, cluster[missing], script, language);
    if (!fallback)
        return style.font;
    const auto rest = first_missing(*fallback, cluster);
    if (rest == cluster.size())
        return fallback;
    // Few fonts have the rare marks, so look for one that has the letter too.
    auto other = fonts_.fallback(*style.family, style.size, cluster[rest], script, language);
    if (other && first_missing(*other, cluster) == cluster.size())
        return other;
    // Another font helps only if it has more of the characters.
    return missing > 0 ? style.font : fallback;
}

void Shaper::shape(const Paragraph &paragraph, std::vector<ShapedItem> &items) {
    if (paragraph.begin == paragraph.end)
        return;
    find_scripts(paragraph);
    const auto style_at = [&](std::uint32_t i) -> const TextStyle & {
        return paragraph.styles[paragraph.style_of.empty() ? 0 : paragraph.style_of[i]];
    };
    const auto level_at = [&](std::uint32_t i) {
        return paragraph.levels.empty() ? std::uint8_t{0} : paragraph.levels[i];
    };

    std::shared_ptr<const Font> font;
    std::uint32_t start = paragraph.begin;
    const auto flush = [&](std::uint32_t end) {
        if (start == end)
            return;
        const auto &style = style_at(start);
        const auto script = scripts_[start - paragraph.begin];
        items.push_back(
            {start, end,
             run(paragraph,
                 {font, script, script == HB_SCRIPT_HAN ? han_language_ : language_of(script),
                  is_cursive(script) ? 0 : style.spacing, (level_at(start) & 1) != 0,
                  font != style.font, start, end})});
    };

    for (auto i = paragraph.begin; i < paragraph.end;) {
        auto next = i + 1;
        if (!paragraph.bounds.empty())
            while (next < paragraph.end && (paragraph.bounds[next] & boundary::grapheme) == 0)
                ++next;
        const auto &style = style_at(i);
        if (paragraph.characters[i] == '\t') {
            flush(i);
            items.push_back({i, next, nullptr});
            start = i = next;
            font = nullptr;
            continue;
        }
        const auto script = scripts_[i - paragraph.begin];
        const auto language = script == HB_SCRIPT_HAN ? han_language_ : language_of(script);
        const bool goes_on = i > start && script == scripts_[start - paragraph.begin] &&
                             level_at(i) == level_at(start) && style.shapes_like(style_at(start));
        auto chosen = choose_font(style, paragraph.characters.subspan(i, next - i), script,
                                  language, goes_on ? font.get() : nullptr);
        if (!chosen)
            chosen = font;
        if (!goes_on || chosen != font) {
            auto end = i;
            // Spaces before a word in the main font are part of the main font too.
            if (goes_on && chosen == style.font)
                while (end > start && is_space(paragraph.characters[end - 1]))
                    --end;
            flush(end);
            start = end;
        }
        font = std::move(chosen);
        i = next;
    }
    flush(paragraph.end);
}

std::shared_ptr<const ShapedRun> Shaper::shape_simple(std::string_view text,
                                                      std::span<const char32_t> characters,
                                                      std::span<const std::uint32_t> offsets,
                                                      const TextStyle &style, bool right_to_left) {
    Paragraph paragraph;
    paragraph.text = text;
    paragraph.characters = characters;
    paragraph.offsets = offsets;
    paragraph.end = static_cast<std::uint32_t>(characters.size());
    return run(paragraph, {style.font, HB_SCRIPT_LATIN, language_of(HB_SCRIPT_LATIN), style.spacing,
                           right_to_left, false, 0, paragraph.end});
}

std::shared_ptr<const ShapedRun> Shaper::run(const Paragraph &paragraph, const Request &request) {
    static const auto users_language = hb_language_from_string(user_language().c_str(), -1);
    const auto language = request.language == user_language()
                              ? users_language
                              : hb_language_from_string(request.language.data(),
                                                        static_cast<int>(request.language.size()));
    // Joined letters also depend on the letters next to the run.
    const auto joins = [&](std::uint32_t i) {
        return !is_space(paragraph.characters[i]) && paragraph.characters[i] != '\t';
    };
    const bool in_context = is_cursive(request.script) &&
                            ((request.begin > paragraph.begin && joins(request.begin - 1)) ||
                             (request.end < paragraph.end && joins(request.end)));
    const auto first = paragraph.offsets[request.begin];
    const auto text = paragraph.text.substr(first, paragraph.offsets[request.end] - first);
    if (in_context || text.size() > longest_cached) {
        auto result = std::make_shared<ShapedRun>();
        fill(paragraph, request, language, in_context, *result);
        return result;
    }

    auto hash = std::hash<std::string_view>()(text);
    hash ^= (request.font->id() * std::size_t{0x9e3779b1}) ^ (hash >> 17);
    auto &slot = cache_[hash % cache_.size()];
    if (slot && slot->text == text && slot->font == request.font &&
        slot->script == request.script && slot->language == language &&
        slot->spacing == request.spacing && slot->right_to_left == request.right_to_left)
        return slot;
    auto result = std::make_shared<CachedRun>();
    fill(paragraph, request, language, false, *result);
    result->text = text;
    result->script = request.script;
    result->language = language;
    slot = result;
    return result;
}

void Shaper::fill(const Paragraph &paragraph, const Request &request, hb_language_t language,
                  bool in_context, ShapedRun &result) {
    auto *const buffer = buffer_.get();
    auto *const font = request.font->shaper();
    hb_buffer_clear_contents(buffer);
    hb_buffer_set_content_type(buffer, HB_BUFFER_CONTENT_TYPE_UNICODE);
    const auto first = paragraph.offsets[request.begin];
    for (auto i = request.begin; i < request.end; ++i) {
        // Zero width, so that broken text does not show boxes.
        const auto c = paragraph.characters[i];
        hb_buffer_add(buffer, is_control(c) ? 0x200b : c, paragraph.offsets[i] - first);
    }
    if (in_context) {
        const auto *characters =
            reinterpret_cast<const hb_codepoint_t *>(paragraph.characters.data());
        hb_buffer_set_length(buffer, 0);
        hb_buffer_add_codepoints(
            buffer, characters + paragraph.begin, static_cast<int>(paragraph.end - paragraph.begin),
            request.begin - paragraph.begin, static_cast<int>(request.end - request.begin));
        unsigned count = 0;
        auto *const infos = hb_buffer_get_glyph_infos(buffer, &count);
        for (unsigned i = 0; i < count; ++i) {
            infos[i].cluster = paragraph.offsets[request.begin + i] - first;
            if (is_control(infos[i].codepoint))
                infos[i].codepoint = 0x200b;
        }
    }
    hb_buffer_set_direction(buffer, request.right_to_left ? HB_DIRECTION_RTL : HB_DIRECTION_LTR);
    hb_buffer_set_script(buffer, request.script);
    hb_buffer_set_language(buffer, language);
    // These flags are made to be combined.
    // NOLINTNEXTLINE(clang-analyzer-optin.core.EnumCastOutOfRange)
    constexpr auto flags = static_cast<hb_buffer_flags_t>(HB_BUFFER_FLAG_BOT | HB_BUFFER_FLAG_EOT);
    hb_buffer_set_flags(buffer, flags);

    static constexpr auto no_ligatures = std::to_array<hb_feature_t>({
        {HB_TAG('l', 'i', 'g', 'a'), 0, HB_FEATURE_GLOBAL_START, HB_FEATURE_GLOBAL_END},
        {HB_TAG('c', 'l', 'i', 'g'), 0, HB_FEATURE_GLOBAL_START, HB_FEATURE_GLOBAL_END},
    });
    hb_shape(font, buffer, no_ligatures.data(),
             request.spacing != 0 ? static_cast<unsigned>(no_ligatures.size()) : 0);

    unsigned count = 0;
    const auto *const infos = hb_buffer_get_glyph_infos(buffer, &count);
    const auto *const positions = hb_buffer_get_glyph_positions(buffer, &count);
    const auto offset = [](hb_position_t value) {
        constexpr float scale = Font::unit / ShapedGlyph::offset_unit;
        return static_cast<std::int16_t>(
            std::clamp(std::round(static_cast<float>(value) * scale), -32767.0F, 32767.0F));
    };
    const bool measure_ink = request.fallback && !is_ideographic(request.script);
    result.font = request.font;
    result.right_to_left = request.right_to_left;
    result.spacing = request.spacing;
    result.glyphs.reserve(count);
    // Whether space may go to the right of a glyph, and not inside of a character.
    const auto ends_character = [&](unsigned i) {
        if (i + 1 < count && infos[i + 1].cluster == infos[i].cluster)
            return false;
        if (i + 1 == count || paragraph.bounds.empty())
            return true;
        const auto offset = first + infos[request.right_to_left ? i : i + 1].cluster;
        const auto place = std::ranges::lower_bound(paragraph.offsets, offset);
        return (paragraph.bounds[static_cast<std::size_t>(place - paragraph.offsets.begin())] &
                boundary::grapheme) != 0;
    };
    float ascent = 0, descent = 0, character_width = 0;
    for (unsigned i = 0; i < count; ++i) {
        float advance = static_cast<float>(positions[i].x_advance) * Font::unit;
        character_width += advance;
        if (request.spacing != 0 && ends_character(i)) {
            advance += std::max(request.spacing, -character_width);
            character_width = 0;
        }
        result.glyphs.push_back({infos[i].codepoint, infos[i].cluster, advance,
                                 offset(positions[i].x_offset), offset(positions[i].y_offset)});
        result.width += advance;
        result.reach = std::max({result.reach, std::abs(static_cast<float>(positions[i].x_offset)),
                                 std::abs(static_cast<float>(positions[i].y_offset))});
        hb_glyph_extents_t extents{};
        if (measure_ink && hb_font_get_glyph_extents(font, infos[i].codepoint, &extents) != 0) {
            const auto top = positions[i].y_offset + extents.y_bearing;
            ascent = std::max(ascent, static_cast<float>(top) * Font::unit);
            descent = std::max(descent, -static_cast<float>(top + extents.height) * Font::unit);
        }
    }
    result.reach *= Font::unit;
    const auto &metrics = request.font->metrics();
    result.ascent = std::min(std::ceil(ascent), metrics.ascent);
    result.descent = std::min(std::ceil(descent), metrics.descent);
}

} // namespace minnow::text
