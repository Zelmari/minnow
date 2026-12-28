#include "text/bidi.hpp"
#include "text/layout.hpp"
#include "text/unicode.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <iterator>
#include <limits>
#include <type_traits>
#include <utility>

#include <malloc.h>

namespace minnow::text {

namespace {

constexpr std::size_t most_text = std::size_t{256} << 10; // the rest is cut off
constexpr std::size_t long_text = 512;                    // does not keep its working memory
constexpr float smallest_size = 1, largest_size = 1024;
constexpr float unlimited = std::numeric_limits<float>::infinity();
// Beyond this, positions are no longer exact to a fraction of a pixel.
constexpr float widest = 100'000;
// Widths that were rounded on the way must still fit.
constexpr float tolerance = 1.0F / 32;
constexpr int most_attempts = 3; // if fonts change all the time

// In addition to the flags in unicode.hpp: a glyph starts at this character.
constexpr std::uint8_t cluster_bound = 0x80;

float finite(float value, float low, float high, float otherwise) {
    return std::isfinite(value) ? std::clamp(value, low, high) : otherwise;
}

bool is_newline(char32_t c) {
    return (c >= '\n' && c <= '\r') || c == 0x85 || c == 0x2028 || c == 0x2029;
}

// Spaces that vanish at the end of a line when the text goes on below.
bool hangs(char32_t c) {
    return c == ' ' || c == '\t' || c == 0x1680 || (c >= 0x2000 && c <= 0x200a && c != 0x2007) ||
           c == 0x200b || c == 0x205f || c == 0x3000;
}

class TextEngine final : public Engine {
  public:
    TextEngine() = default;
    ~TextEngine() override { shared_->fonts.stop_watching(); } // layouts may outlive it
    TextEngine(const TextEngine &) = delete;
    TextEngine &operator=(const TextEngine &) = delete;

    bool ready() { return shared_->fonts.ready(); }

    std::unique_ptr<Layout> layout(std::string_view text, const Style &style,
                                   const Options &options, std::span<const Span> spans) override;

    void shrink() noexcept override {
        shaper_.shrink();
        release_memory();
        shared_->glyphs.shrink();
        shared_->fonts.shrink();
        malloc_trim(0);
    }

    void fonts_changed() override {
        shaper_.shrink();
        release_memory();
        shared_->glyphs.clear();
        shared_->fonts.forget();
    }

    void on_outdated(Loop &loop, std::function<void()> changed) override {
        shared_->fonts.watch(loop, std::move(changed));
    }

  private:
    using Look = FinishedLayout::Look;
    using Piece = FinishedLayout::Piece;
    using Line = FinishedLayout::Line;

    // Characters of one line that become one piece.
    struct Segment {
        std::uint32_t begin, end;
        std::shared_ptr<const ShapedRun> run;
        std::uint32_t run_begin;
        std::uint16_t style;
        std::uint8_t level;
        bool ellipsis, hidden;
    };
    // The characters of a line that are replaced by an ellipsis.
    struct Gap {
        std::uint32_t begin = 0, end = 0;
        std::shared_ptr<const ShapedRun> ellipsis; // null if there is no room even for that
        std::uint16_t style = 0;
    };

    std::unique_ptr<FinishedLayout> lay_out(std::string_view text, const Style &style,
                                            const Options &options, std::span<const Span> spans);
    void read_text(std::string_view text);
    void read_styles(const Style &style, std::span<const Span> spans);
    // number: of the span
    std::uint16_t add_style(const Style &style, const Span *span = nullptr, int number = 0);
    void read_paragraph(std::uint32_t begin, std::uint32_t end);
    void find_clusters(std::uint32_t begin, std::uint32_t end);
    void break_paragraph(std::uint32_t begin, std::uint32_t end, bool more);
    std::uint32_t line_end(std::uint32_t begin, std::uint32_t end) const;
    void shorten(std::uint32_t begin, std::uint32_t end, bool always);
    std::shared_ptr<const ShapedRun> shape_ellipsis(const TextStyle &style);
    void add_line(std::uint32_t begin, std::uint32_t end, bool wrapped, const Gap *gap);
    void add_segments(std::uint32_t begin, std::uint32_t end, std::uint32_t visible_end);
    Piece make_piece(Segment &segment) const;
    void sort_pieces(std::span<Piece> pieces);
    void align();
    void release_memory() noexcept;

    std::uint16_t style_at(std::uint32_t i) const {
        return style_of_.empty() ? std::uint16_t{0}
                                 : style_of_[std::min<std::size_t>(i, style_of_.size() - 1)];
    }
    std::uint8_t level_at(std::uint32_t i) const {
        return levels_.empty() ? std::uint8_t{0} : levels_[i];
    }
    bool can_cut(std::uint32_t i) const {
        constexpr auto both = boundary::grapheme | cluster_bound;
        return (bounds_[i] & both) == both;
    }
    std::uint32_t count() const { return static_cast<std::uint32_t>(characters_.size()); }
    float space_width() const {
        const auto &font = styles_.front().font;
        return font ? font->metrics().space : 0;
    }
    float tab_width(float x) const {
        const float every = space_width() * options_.tab_width;
        return every > 0 ? every - std::fmod(x, every) : 0;
    }

    std::shared_ptr<Shared> shared_ = std::make_shared<Shared>();
    Shaper shaper_{shared_->fonts};
    Bidi bidi_;

    // The text that is being laid out. Kept between calls to reuse the memory.
    FinishedLayout *result_ = nullptr;
    Options options_;
    float max_width_ = unlimited;
    std::vector<char32_t> characters_;
    std::vector<std::uint32_t> offsets_; // one more than characters
    std::vector<std::uint8_t> bounds_;   // the same; empty until something needs it
    std::vector<std::uint8_t> levels_;   // empty if everything runs from left to right
    std::vector<float> advances_;        // of each cluster, at its first character
    std::vector<TextStyle> styles_;
    std::vector<std::uint16_t> style_of_; // empty if there is one style
    std::vector<ShapedItem> items_;       // of the current paragraph
    std::vector<Segment> segments_;       // of the current line
    std::vector<Piece> pieces_, sorted_;
    std::vector<std::uint8_t> piece_levels_;
    std::vector<std::uint32_t> order_;
    std::vector<Line> lines_;
    std::uint8_t paragraph_level_ = 0;
    bool ascii_ = false;
};

void TextEngine::release_memory() noexcept {
    // Clearing a vector or assigning {} keeps its memory.
    const auto release = [](auto &...vectors) {
        (std::remove_reference_t<decltype(vectors)>().swap(vectors), ...);
    };
    release(characters_, offsets_, bounds_, levels_, advances_, styles_, style_of_, items_,
            segments_, pieces_, sorted_, piece_levels_, order_, lines_);
    bidi_.release();
}

void TextEngine::read_text(std::string_view text) {
    characters_.clear();
    offsets_.clear();
    bounds_.clear();
    levels_.clear();
    ascii_ = true;
    for (std::uint32_t at = 0; at < text.size();) {
        const auto byte = static_cast<unsigned char>(text[at]);
        offsets_.push_back(at);
        if (byte < 0x80) {
            ascii_ = ascii_ && byte >= 0x20 && byte < 0x7f;
            characters_.push_back(byte);
            ++at;
        } else {
            ascii_ = false;
            const auto [character, length] = decode(text, at);
            characters_.push_back(character);
            at += length;
        }
    }
    offsets_.push_back(static_cast<std::uint32_t>(text.size()));
    if (!ascii_ && needs_bidi(characters_))
        levels_.resize(characters_.size());
}

std::uint16_t TextEngine::add_style(const Style &style, const Span *span, int number) {
    TextStyle added;
    added.size = std::round(finite(style.size, smallest_size, largest_size, 13) * 64) / 64;
    added.spacing = finite(style.letter_spacing, -added.size, 16 * added.size, 0);
    added.family =
        &shared_->fonts.family(style.family, std::clamp(style.weight, 1, 1000), style.italic);
    added.font = shared_->fonts.primary(*added.family, added.size);

    Look look;
    look.underline = style.underline;
    look.strikethrough = style.strikethrough;
    if (span != nullptr && span->has_color) {
        look.has_color = true;
        look.color = span->color;
    }
    if (added.font && (look.underline || look.strikethrough)) {
        const auto &metrics = added.font->metrics();
        look.underline_y = metrics.underline;
        look.underline_size = metrics.underline_size;
        look.strikethrough_y = metrics.strikethrough;
        look.strikethrough_size = metrics.strikethrough_size;
    }
    if (span != nullptr) {
        const auto metrics = added.font ? added.font->metrics() : FontMetrics{};
        result_->spans_->push_back({span->background, metrics.ascent, metrics.descent, number});
    }
    styles_.push_back(std::move(added));
    result_->looks_.push_back(look);
    return static_cast<std::uint16_t>(styles_.size() - 1);
}

void TextEngine::read_styles(const Style &style, std::span<const Span> spans) {
    styles_.clear();
    style_of_.clear();
    result_->looks_.reserve(1 + spans.size());
    add_style(style);
    if (!spans.empty())
        result_->spans_ = std::make_unique<std::vector<FinishedLayout::SpanLook>>();
    for (const auto &span : spans) {
        const auto place = [&](std::size_t offset) {
            return std::ranges::lower_bound(offsets_, offset) - offsets_.begin();
        };
        const auto text_size = std::size_t{offsets_.back()};
        const auto begin = place(std::min(span.begin, text_size));
        const auto end = place(std::min(span.end, text_size));
        if (begin >= end || styles_.size() > std::numeric_limits<std::uint16_t>::max())
            continue;
        if (style_of_.empty())
            style_of_.resize(characters_.size());
        std::fill(style_of_.begin() + begin, style_of_.begin() + end,
                  add_style(span.style, &span, static_cast<int>(&span - spans.data())));
    }
}

std::unique_ptr<Layout> TextEngine::layout(std::string_view text, const Style &style,
                                           const Options &options, std::span<const Span> spans) {
    auto &fonts = shared_->fonts;
    fonts.check_files(coarse_time());
    for (int attempt = 1;; ++attempt) {
        const auto before = fonts.changes();
        auto result = lay_out(text, style, options, spans);
        if (fonts.changes() == before || attempt == most_attempts)
            return result;
    }
}

std::unique_ptr<FinishedLayout> TextEngine::lay_out(std::string_view text, const Style &style,
                                                    const Options &options,
                                                    std::span<const Span> spans) {
    auto result = std::make_unique<FinishedLayout>();
    result_ = result.get();
    result->shared_ = shared_;
    if (text.size() > most_text) {
        std::size_t end = most_text;
        while (end > most_text - 4 && (static_cast<unsigned char>(text[end]) & 0xc0) == 0x80)
            --end;
        text = text.substr(0, end);
        result->shortened_ = true;
    }
    result->text_ = text;
    options_ = options;
    options_.line_height = finite(options.line_height, 0, 16, 0);
    options_.tab_width = finite(options.tab_width, 0, 100, 8);
    max_width_ = options.max_width == 0 || !(options.max_width < widest)
                     ? unlimited
                     : std::max(options.max_width, 0.0F);
    pieces_.clear();
    lines_.clear();
    paragraph_level_ = 0;
    read_text(result->text_);
    read_styles(style, spans);

    for (std::uint32_t begin = 0;;) {
        auto end = ascii_ ? count() : begin;
        while (end < count() && !is_newline(characters_[end]))
            ++end;
        const bool more = end < count();
        read_paragraph(begin, end);
        break_paragraph(begin, end, more);
        if (!more)
            break;
        if (options_.max_lines > 0 && std::cmp_greater_equal(lines_.size(), options_.max_lines)) {
            result->shortened_ = true;
            break;
        }
        const bool pair =
            characters_[end] == '\r' && end + 1 < count() && characters_[end + 1] == '\n';
        begin = end + (pair ? 2 : 1);
    }
    align();
    result->pieces_.assign(std::make_move_iterator(pieces_.begin()),
                           std::make_move_iterator(pieces_.end()));
    result->lines_ = lines_;
    // Tabs have lines but no glyphs.
    for (const auto &look : result->looks_) {
        if (look.underline)
            result->reach_ = std::max(result->reach_, look.underline_y + look.underline_size);
        if (look.strikethrough)
            result->reach_ =
                std::max(result->reach_, std::abs(look.strikethrough_y) + look.strikethrough_size);
    }
    for (const auto &piece : result->pieces_)
        if (piece.run)
            result->reach_ =
                std::max(result->reach_, largest_glyph(*piece.run->font) + piece.run->reach);
    pieces_.clear();
    items_.clear();
    segments_.clear();
    if (characters_.size() > long_text) {
        release_memory();
        shaper_.release_memory();
    }
    return result;
}

// Finds direction, fonts and glyphs.
void TextEngine::read_paragraph(std::uint32_t begin, std::uint32_t end) {
    items_.clear();
    const auto characters = std::span(characters_).subspan(begin, end - begin);
    if (!levels_.empty())
        paragraph_level_ = bidi_.levels(characters, Direction::automatic, paragraph_level_,
                                        std::span(levels_).subspan(begin, end - begin));
    const auto &style = styles_.front();
    if (!style.font || begin == end)
        return;
    if (ascii_ && style_of_.empty() && style.font->covers_ascii()) {
        items_.push_back(
            {begin, end,
             shaper_.shape_simple(result_->text_, characters_, offsets_, style, false)});
        return;
    }
    Paragraph paragraph;
    paragraph.text = result_->text_;
    paragraph.characters = characters_;
    paragraph.offsets = offsets_;
    if (!ascii_) {
        bounds_.resize(characters_.size() + 1);
        find_graphemes(characters, std::span(bounds_).subspan(begin, end - begin + 1));
        paragraph.bounds = bounds_;
    }
    paragraph.levels = levels_;
    paragraph.style_of = style_of_;
    paragraph.styles = styles_;
    paragraph.begin = begin;
    paragraph.end = end;
    shaper_.shape(paragraph, items_);
}

// Notes how wide each cluster is and where it starts, for cutting lines.
void TextEngine::find_clusters(std::uint32_t begin, std::uint32_t end) {
    bounds_.resize(characters_.size() + 1);
    advances_.resize(characters_.size());
    find_graphemes(std::span(characters_).subspan(begin, end - begin),
                   std::span(bounds_).subspan(begin, end - begin + 1));
    std::fill(advances_.begin() + begin, advances_.begin() + end, 0.0F);
    bounds_[begin] |= cluster_bound;
    bounds_[end] |= cluster_bound;
    for (const auto &item : items_) {
        bounds_[item.begin] |= cluster_bound;
        if (!item.run)
            continue;
        auto at = item.begin;
        const auto &glyphs = item.run->glyphs;
        for (std::size_t i = 0; i < glyphs.size(); ++i) {
            const auto &glyph = glyphs[item.run->right_to_left ? glyphs.size() - 1 - i : i];
            while (at + 1 < item.end && offsets_[at + 1] <= offsets_[item.begin] + glyph.cluster)
                ++at;
            bounds_[at] |= cluster_bound;
            advances_[at] += glyph.advance;
        }
    }
}

void TextEngine::break_paragraph(std::uint32_t begin, std::uint32_t end, bool more) {
    const auto is_last = [&] {
        return options_.max_lines > 0 && std::cmp_equal(lines_.size() + 1, options_.max_lines);
    };
    const bool can_shorten = options_.shorten != Shorten::none && styles_.front().font;
    float width = 0;
    for (const auto &item : items_)
        width += item.run ? item.run->width : tab_width(width);
    const bool fits = width <= max_width_ + tolerance;
    if (fits && !(is_last() && more && can_shorten))
        return add_line(begin, end, false, nullptr);

    find_clusters(begin, end);
    if (options_.wrap == Wrap::none) {
        if (can_shorten)
            return shorten(begin, end, is_last() && more);
        return add_line(begin, end, false, nullptr);
    }
    find_lines(std::span(characters_).subspan(begin, end - begin),
               std::span(bounds_).subspan(begin, end - begin + 1));
    while (true) {
        const auto next = line_end(begin, end);
        const bool whole = next == end;
        if (is_last() && (!whole || more)) {
            result_->shortened_ = true;
            if (can_shorten)
                return shorten(begin, end, more);
            return add_line(begin, next, false, nullptr);
        }
        add_line(begin, next, !whole, nullptr);
        if (whole)
            return;
        begin = next;
    }
}

// Where the line that starts at begin has to end so that it fits.
std::uint32_t TextEngine::line_end(std::uint32_t begin, std::uint32_t end) const {
    float x = 0;
    std::uint32_t between_words = begin, anywhere = begin;
    for (auto i = begin; i < end; ++i) {
        if (i > begin && can_cut(i)) {
            anywhere = i;
            if ((bounds_[i] & boundary::line) != 0 || options_.wrap == Wrap::anywhere)
                between_words = i;
        }
        const float width = characters_[i] == '\t' ? tab_width(x) : advances_[i];
        if (!hangs(characters_[i]) && x + width > max_width_ + tolerance) {
            if (between_words > begin)
                return between_words;
            if (anywhere > begin)
                return anywhere;
        }
        x += width;
    }
    return end;
}

// Null if it is empty.
std::shared_ptr<const ShapedRun> TextEngine::shape_ellipsis(const TextStyle &style) {
    constexpr std::size_t most = 16;
    const auto shaped = [&](std::string_view text) -> std::shared_ptr<const ShapedRun> {
        std::array<char32_t, most> characters;
        std::array<std::uint32_t, most + 1> offsets{};
        std::size_t count = 0, at = 0;
        while (at < text.size() && count < most) {
            const auto decoded = decode(text, at);
            if (!style.font->covers(decoded.character))
                return nullptr;
            characters[count++] = decoded.character;
            at += decoded.length;
            offsets[count] = static_cast<std::uint32_t>(at);
        }
        return shaper_.shape_simple(text.substr(0, at), std::span(characters).first(count),
                                    std::span(offsets).first(count + 1), style, false);
    };
    if (options_.ellipsis.empty())
        return nullptr;
    auto run = shaped(options_.ellipsis);
    return run ? run : shaped("...");
}

// Makes one line of all the characters, with an ellipsis for those that do not fit.
void TextEngine::shorten(std::uint32_t begin, std::uint32_t end, bool always) {
    result_->shortened_ = true;
    // If more lines are hidden below, the ellipsis can only be at the end.
    const auto mode = always ? Shorten::end : options_.shorten;
    const auto advance = [&](std::uint32_t i) {
        return characters_[i] == '\t' ? space_width() : advances_[i];
    };
    Gap gap;
    gap.style = style_at(begin);
    // The style at the cut decides how wide the ellipsis is, and that moves the cut.
    for (int attempt = 0; attempt < 2; ++attempt) {
        gap.begin = begin;
        gap.end = end;
        gap.ellipsis = shape_ellipsis(styles_[gap.style]);
        const float room = max_width_ + tolerance - (gap.ellipsis ? gap.ellipsis->width : 0);
        if (room < 0) {
            gap.ellipsis = nullptr;
            break;
        }
        float suffix = 0;
        if (mode != Shorten::end) {
            const float most = mode == Shorten::middle ? room / 2 : room;
            float width = 0;
            for (auto i = end; i > begin && width <= most;) {
                width += advance(--i);
                if (width <= most && can_cut(i)) {
                    gap.end = i;
                    suffix = width;
                }
            }
        }
        if (mode != Shorten::start) {
            float width = suffix;
            for (auto i = begin; i < gap.end;) {
                do
                    width += advance(i++);
                while (i < gap.end && !can_cut(i));
                if (width > room)
                    break;
                gap.begin = i;
            }
        }
        const auto at_cut = mode == Shorten::start ? gap.end : gap.begin - (gap.begin > begin);
        const auto style = style_at(at_cut);
        if (style == gap.style)
            break;
        gap.style = style;
    }
    add_line(begin, end, false, &gap);
}

// Splits the characters from begin to end where the run, look or direction changes.
void TextEngine::add_segments(std::uint32_t begin, std::uint32_t end, std::uint32_t visible_end) {
    auto item = std::ranges::upper_bound(items_, begin, {}, &ShapedItem::end);
    for (auto at = begin; at < end;) {
        while (item != items_.end() && item->end <= at)
            ++item;
        const bool hidden = at >= visible_end || item == items_.end();
        auto limit = item == items_.end() ? end : std::min(end, item->end);
        if (!hidden)
            limit = std::min(limit, visible_end);
        const auto level = level_at(at);
        const auto style = style_at(at);
        auto next = limit;
        if (!levels_.empty() || !style_of_.empty()) {
            next = at + 1;
            while (next < limit && level_at(next) == level && style_at(next) == style)
                ++next;
        }
        segments_.push_back({at, next, hidden ? nullptr : item->run,
                             hidden ? 0 : offsets_[item->begin], style, level, false, hidden});
        at = next;
    }
}

FinishedLayout::Piece TextEngine::make_piece(Segment &segment) const {
    Piece piece;
    piece.run_begin = segment.run_begin;
    piece.begin = offsets_[segment.begin];
    piece.end = offsets_[segment.end];
    piece.look = segment.style;
    piece.level = segment.level;
    piece.ellipsis = segment.ellipsis;
    if (!segment.run)
        return piece;
    const auto &glyphs = segment.run->glyphs;
    piece.last_glyph = static_cast<std::uint32_t>(glyphs.size());
    if (!segment.ellipsis) {
        // Clusters go up from left to right, or down if the text runs to the left.
        const bool down = segment.run->right_to_left;
        const auto position = [&](std::uint32_t offset) {
            const auto place = std::ranges::partition_point(glyphs, [&](const ShapedGlyph &glyph) {
                return (segment.run_begin + glyph.cluster < offset) != down;
            });
            return static_cast<std::uint32_t>(place - glyphs.begin());
        };
        piece.first_glyph = position(down ? piece.end : piece.begin);
        piece.last_glyph = position(down ? piece.begin : piece.end);
    }
    for (auto i = piece.first_glyph; i < piece.last_glyph; ++i)
        piece.width += glyphs[i].advance;
    // Less space between letters is taken from the last glyph of a character. That
    // can be a mark that has no width and stands alone at the end of a line.
    piece.width = std::max(piece.width, 0.0F);
    piece.run = std::move(segment.run);
    return piece;
}

void TextEngine::add_line(std::uint32_t begin, std::uint32_t end, bool wrapped, const Gap *gap) {
    auto visible_end = end;
    while (wrapped && visible_end > begin && hangs(characters_[visible_end - 1]))
        --visible_end;
    if (!levels_.empty())
        reset_trailing_levels(std::span(characters_).subspan(begin, end - begin), paragraph_level_,
                              std::span(levels_).subspan(begin, end - begin));

    segments_.clear();
    if (gap == nullptr) {
        add_segments(begin, end, visible_end);
    } else {
        add_segments(begin, gap->begin, gap->begin);
        // Like punctuation, it belongs to the text around it if both sides run in
        // the same direction, and else to the paragraph.
        const auto before = gap->begin > begin ? level_at(gap->begin - 1) : paragraph_level_;
        const auto after = gap->end < end ? level_at(gap->end) : paragraph_level_;
        const auto level = ((before ^ after) & 1) == 0 ? std::min(before, after) : paragraph_level_;
        segments_.push_back(
            {gap->begin, gap->end, gap->ellipsis, 0, gap->style, level, true, false});
        add_segments(gap->end, end, end);
    }

    Line line;
    line.begin = offsets_[begin];
    line.end = offsets_[end];
    line.level = paragraph_level_;
    line.wrapped = wrapped;
    line.first_piece = static_cast<std::uint32_t>(pieces_.size());

    float ascent = 0, descent = 0, line_gap = 0;
    const auto make_room = [&](std::uint16_t style_index, const ShapedRun *run) {
        const auto &style = styles_[style_index];
        const auto metrics = style.font ? style.font->metrics() : FontMetrics{};
        float above = metrics.ascent, below = metrics.descent;
        if (options_.line_height > 0) {
            const float height = std::round(options_.line_height * style.size);
            above += std::floor((height - above - below) / 2);
            below = height - above;
        } else {
            line_gap = std::max(line_gap, metrics.gap);
            if (run != nullptr) {
                above = std::max(above, run->ascent);
                below = std::max(below, run->descent);
            }
        }
        ascent = std::max(ascent, above);
        descent = std::max(descent, below);
    };

    for (auto &segment : segments_) {
        make_room(segment.style, segment.run.get());
        const bool tab = !segment.run && !segment.hidden && !segment.ellipsis;
        pieces_.push_back(make_piece(segment));
        if (tab)
            pieces_.back().width = gap == nullptr ? tab_width(line.width) : space_width();
        line.width += pieces_.back().width;
    }
    if (segments_.empty())
        make_room(style_at(begin), nullptr);

    const auto on_line = std::span(pieces_).subspan(line.first_piece);
    if (!levels_.empty())
        sort_pieces(on_line);
    float x = 0;
    for (auto &piece : on_line) {
        piece.x = x;
        x += piece.width;
    }
    // Letter spacing goes between letters, not after the last one.
    for (std::size_t i = on_line.size(); i > 0; --i)
        if (on_line[i - 1].width > 0) {
            if (on_line[i - 1].run)
                line.width = std::max(0.0F, line.width - on_line[i - 1].run->spacing);
            break;
        }

    line.last_piece = static_cast<std::uint32_t>(pieces_.size());
    const float bottom = lines_.empty() ? 0 : lines_.back().top + lines_.back().height + line_gap;
    line.top = bottom;
    line.height = std::max(ascent + descent, 1.0F);
    line.baseline = bottom + ascent;
    lines_.push_back(line);
}

// From the order of the text to the order from left to right.
void TextEngine::sort_pieces(std::span<Piece> pieces) {
    piece_levels_.clear();
    for (const auto &piece : pieces)
        piece_levels_.push_back(piece.level);
    order_.resize(pieces.size());
    visual_order(piece_levels_, order_);
    sorted_.clear();
    for (const auto i : order_)
        sorted_.push_back(std::move(pieces[i]));
    std::ranges::move(sorted_, pieces.begin());
}

void TextEngine::align() {
    for (const auto &line : lines_)
        result_->width_ = std::max(result_->width_, line.width);
    result_->height_ = lines_.back().top + lines_.back().height;
    const float box = std::isfinite(max_width_) ? max_width_ : result_->width_;
    for (auto &line : lines_) {
        const bool right_to_left = (line.level & 1) != 0;
        const float room = box - line.width;
        const auto align = options_.align;
        if (align == Align::center)
            line.x = room / 2;
        else if (align == Align::right || (align == Align::start && right_to_left) ||
                 (align == Align::end && !right_to_left))
            line.x = room;
        // Text that is too wide keeps its beginning visible.
        if (room < 0)
            line.x = right_to_left ? room : 0;
    }
}

} // namespace

Result<std::unique_ptr<Engine>> Engine::create() {
    auto engine = std::make_unique<TextEngine>();
    if (!engine->ready())
        return failure("No fonts were found. Install Fontconfig and at least one TrueType or "
                       "OpenType font, for example Noto Sans.");
    return engine;
}

} // namespace minnow::text
