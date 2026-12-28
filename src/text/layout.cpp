#include "text/layout.hpp"

#include "text/unicode.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <iterator>
#include <limits>

namespace minnow::text {

namespace {

constexpr float farthest = 1'000'000; // in pixels, to stay within an int

// Collects glyphs of one color, because the canvas draws many at once.
class Batch {
  public:
    explicit Batch(paint::Canvas &canvas) : canvas_(canvas) {}
    void add(const Glyph &glyph, int x, int y, paint::Color color) {
        if (glyph.image.data == nullptr)
            return;
        if (count_ == glyphs_.size() || color != color_)
            flush();
        color_ = color;
        glyphs_[count_++] = {&glyph.image, x, y};
    }
    void flush() {
        if (count_ > 0)
            canvas_.glyphs(std::span(glyphs_).first(count_), color_);
        count_ = 0;
    }

  private:
    paint::Canvas &canvas_;
    std::array<paint::PlacedGlyph, 64> glyphs_{};
    std::size_t count_ = 0;
    paint::Color color_;
};

// Calls found(i, x) for each character stops[i] that starts in a piece, with the
// distance from where the piece starts in reading direction. A glyph for several
// characters, such as a ligature, is divided evenly.
template <typename Found>
void walk(const FinishedLayout::Piece &piece, std::span<const std::uint32_t> stops, Found found) {
    auto next =
        static_cast<std::size_t>(std::ranges::lower_bound(stops, piece.begin) - stops.begin());
    const auto end =
        static_cast<std::size_t>(std::ranges::lower_bound(stops, piece.end) - stops.begin());
    if (!piece.run || piece.ellipsis) {
        for (; next < end; ++next)
            found(next, 0.0F);
        return;
    }
    const auto &glyphs = piece.run->glyphs;
    const auto count = piece.last_glyph - piece.first_glyph;
    const auto glyph = [&](std::uint32_t i) -> const ShapedGlyph & {
        return glyphs[piece.run->right_to_left ? piece.last_glyph - 1 - i : piece.first_glyph + i];
    };
    float x = 0;
    for (std::uint32_t i = 0; i < count && next < end;) {
        const auto cluster = glyph(i).cluster;
        float width = 0;
        for (; i < count && glyph(i).cluster == cluster; ++i)
            width += glyph(i).advance;
        const auto cluster_end = i < count ? piece.run_begin + glyph(i).cluster : piece.end;
        auto last = next;
        while (last < end && stops[last] < cluster_end)
            ++last;
        const auto parts = static_cast<float>(last - next);
        for (float part = 0; next < last; ++next, ++part)
            found(next, x + width * part / parts);
        x += width;
    }
    for (; next < end; ++next)
        found(next, x);
}

// The place in the line of a distance that walk() returned.
float place(const FinishedLayout::Piece &piece, float distance) {
    return (piece.level & 1) != 0 ? piece.x + piece.width - distance : piece.x + distance;
}

} // namespace

void FinishedLayout::draw(paint::Canvas &canvas, paint::Point top_left, paint::Color color) {
    shared_->fonts.finish_search();
    if (!(std::abs(top_left.x) < farthest) || !(std::abs(top_left.y) < farthest))
        return;
    if (spans_)
        draw_backgrounds(canvas, top_left);
    const auto now = coarse_time();
    shared_->fonts.check_files(now);
    const auto visible = canvas.visible();
    const float left = static_cast<float>(visible.x) - reach_;
    const float right = static_cast<float>(visible.x + visible.width) + reach_;
    const float top = static_cast<float>(visible.y) - reach_;
    const float bottom = static_cast<float>(visible.y + visible.height) + reach_;
    Batch batch(canvas);
    for (const auto &line : lines_) {
        const float baseline = std::round(top_left.y + line.baseline);
        if (!(std::abs(baseline) < farthest) || !(std::abs(line.x) < farthest) || baseline > bottom)
            break;
        if (baseline < top)
            continue;
        const auto on_line = pieces(line);
        for (std::size_t i = 0; i < on_line.size(); ++i) {
            const auto &piece = on_line[i];
            const auto &look = looks_[piece.look];
            const auto own_color = look.has_color ? look.color : color;
            float x = top_left.x + line.x + piece.x;
            // One line below all neighbors that look the same, without seams.
            if ((look.underline || look.strikethrough) &&
                (i == 0 || on_line[i - 1].look != piece.look)) {
                float width = 0;
                for (auto j = i; j < on_line.size() && on_line[j].look == piece.look; ++j)
                    width += on_line[j].width;
                paint::Fill fill;
                fill.kind = paint::Fill::Kind::solid;
                fill.color = own_color;
                if (look.underline)
                    canvas.box({x, baseline + look.underline_y, width, look.underline_size}, {},
                               fill);
                if (look.strikethrough)
                    canvas.box({x, baseline + look.strikethrough_y, width, look.strikethrough_size},
                               {}, fill);
            }
            if (!piece.run)
                continue;
            for (auto j = piece.first_glyph; j < piece.last_glyph; ++j) {
                const auto &shaped = piece.run->glyphs[j];
                const float exact = x + static_cast<float>(shaped.x) * ShapedGlyph::offset_unit;
                x += shaped.advance;
                if (!(std::abs(exact) < farthest) || exact < left || exact > right)
                    continue;
                const auto quarters = static_cast<int>(std::floor(exact * 4 + 0.5F));
                const auto *glyph = shared_->glyphs.find(
                    piece.run->font, shaped.id, static_cast<unsigned>(quarters & 3), own_color);
                const auto up = static_cast<int>(
                    std::lround(static_cast<float>(shaped.y) * ShapedGlyph::offset_unit));
                // Color glyphs exist only for whole pixels.
                const int pixel = glyph->image.colored ? (quarters + 2) >> 2 : quarters >> 2;
                batch.add(*glyph, pixel + glyph->left, static_cast<int>(baseline) - glyph->top - up,
                          own_color);
            }
        }
    }
    batch.flush();
    shared_->glyphs.finish_drawing(now);
}

// Before all letters, because those can reach into the part next to them.
void FinishedLayout::draw_backgrounds(paint::Canvas &canvas, paint::Point top_left) const {
    for (const auto &line : lines_) {
        const float baseline = std::round(top_left.y + line.baseline);
        if (!(std::abs(baseline) < farthest) || !(std::abs(line.x) < farthest))
            break;
        const auto on_line = pieces(line);
        for (std::size_t i = 0; i < on_line.size();) {
            const auto look = on_line[i].look;
            const float begin = top_left.x + line.x + on_line[i].x;
            float end = begin;
            for (; i < on_line.size() && on_line[i].look == look; ++i)
                end += on_line[i].width;
            if (look == 0 || (*spans_)[look - 1U].background.alpha == 0)
                continue;
            // Whole pixels, so that nothing shines through between two parts.
            const auto &span = (*spans_)[look - 1U];
            const float left = std::round(begin), top = std::round(baseline - span.ascent);
            paint::Fill fill;
            fill.kind = paint::Fill::Kind::solid;
            fill.color = span.background;
            canvas.box(
                {left, top, std::round(end) - left, std::round(baseline + span.descent) - top}, {},
                fill);
        }
    }
}

int FinishedLayout::span_at(paint::Point point) const noexcept {
    if (!spans_ || !(point.y >= 0) || point.y >= height_)
        return -1;
    const auto &line = lines_[line_at(point.y)];
    const float x = point.x - line.x;
    for (const auto &piece : pieces(line))
        if (x >= piece.x && x < piece.x + piece.width)
            return piece.look == 0 ? -1 : (*spans_)[piece.look - 1U].span;
    return -1;
}

// Where the characters of a line start that can have the caret before them. The
// end of the line is included, unless it is the start of the next one.
std::vector<std::uint32_t> FinishedLayout::characters(const Line &line) const {
    std::vector<char32_t> decoded;
    std::vector<std::uint32_t> offsets;
    for (auto at = line.begin; at < line.end;) {
        const auto [character, length] = decode(text_, at);
        decoded.push_back(character);
        offsets.push_back(at);
        at += length;
    }
    std::vector<std::uint8_t> bounds(decoded.size() + 1);
    find_graphemes(decoded, bounds);
    std::vector<std::uint32_t> result;
    result.reserve(decoded.size() + 1);
    for (std::size_t i = 0; i < decoded.size(); ++i)
        if (i == 0 || (bounds[i] & boundary::grapheme) != 0)
            result.push_back(offsets[i]);
    if (!line.wrapped || result.empty())
        result.push_back(line.end);
    for (const auto &piece : pieces(line))
        if (piece.ellipsis)
            std::erase_if(result, [&](std::uint32_t offset) {
                return offset > piece.begin && offset < piece.end;
            });
    return result;
}

// Where text of both directions meets, a caret could stand at two places. It
// stands at the edge of the text with the lower level, which is the place where
// the surrounding text continues.
std::vector<FinishedLayout::Stop> FinishedLayout::stops(const Line &line) const {
    const auto offsets = characters(line);
    constexpr std::uint8_t unknown = 255;
    struct Edge {
        float x = 0;
        std::uint8_t level = unknown;
    };
    std::vector<Edge> edges(offsets.size());
    const auto offer = [&](std::size_t i, float x, std::uint8_t level) {
        if (level < edges[i].level)
            edges[i] = {x, level};
    };
    const float start = (line.level & 1) != 0 ? line.width : 0;
    offer(0, start, line.level);
    if (offsets.back() == line.end)
        offer(offsets.size() - 1, line.width - start, line.level);
    for (const auto &piece : pieces(line)) {
        walk(piece, offsets,
             [&](std::size_t i, float distance) { offer(i, place(piece, distance), piece.level); });
        const auto after = std::ranges::lower_bound(offsets, piece.end);
        if (after != offsets.end() && *after == piece.end)
            offer(static_cast<std::size_t>(after - offsets.begin()), place(piece, piece.width),
                  piece.level);
    }
    std::vector<Stop> result;
    result.reserve(offsets.size());
    // The letter spacing at the edge is not part of the line.
    for (std::size_t i = 0; i < offsets.size(); ++i)
        result.push_back({offsets[i], line.x + std::clamp(edges[i].x, 0.0F, line.width)});
    return result;
}

std::size_t FinishedLayout::line_of(std::size_t offset) const noexcept {
    const auto after = std::ranges::upper_bound(lines_, offset, {}, &Line::begin);
    return static_cast<std::size_t>(std::max<std::ptrdiff_t>(after - lines_.begin(), 1) - 1);
}

std::size_t FinishedLayout::line_at(float y) const noexcept {
    std::size_t result = 0;
    while (result + 1 < lines_.size() && y >= lines_[result + 1].top)
        ++result;
    return result;
}

std::size_t FinishedLayout::offset_at(paint::Point point) const {
    const auto places = stops(lines_[line_at(point.y)]);
    return std::ranges::min_element(places, {},
                                    [&](const Stop &stop) { return std::abs(stop.x - point.x); })
        ->offset;
}

paint::Rect FinishedLayout::caret(std::size_t offset) const {
    const auto &line = lines_[line_of(offset)];
    const auto places = stops(line);
    const auto after = std::ranges::upper_bound(places, offset, {}, &Stop::offset);
    const auto &stop = after == places.begin() ? *after : *(after - 1);
    return {stop.x, line.top, 0, line.height};
}

std::vector<paint::Rect> FinishedLayout::selection(std::size_t begin, std::size_t end) const {
    std::vector<paint::Rect> result;
    if (begin >= end)
        return result;
    for (const auto &line : lines_) {
        if (begin >= line.end || end <= line.begin)
            continue;
        const auto offsets = characters(line);
        const auto first_on_line = result.size();
        for (const auto &piece : pieces(line)) {
            if (begin >= piece.end || end <= piece.begin)
                continue;
            float from = 0, to = piece.width;
            bool found_end = false;
            if (!piece.ellipsis)
                walk(piece, offsets, [&](std::size_t i, float distance) {
                    if (offsets[i] <= begin)
                        from = distance;
                    if (offsets[i] >= end && !found_end) {
                        to = distance;
                        found_end = true;
                    }
                });
            const float a = line.x + place(piece, from), b = line.x + place(piece, to);
            const paint::Rect rect{std::min(a, b), line.top, std::abs(b - a), line.height};
            if (rect.width <= 0)
                continue;
            if (result.size() > first_on_line &&
                std::abs(result.back().x + result.back().width - rect.x) < 0.01F)
                result.back().width = rect.x + rect.width - result.back().x;
            else
                result.push_back(rect);
        }
    }
    return result;
}

std::size_t FinishedLayout::word_from(std::size_t offset, bool forward) const {
    std::vector<char32_t> decoded;
    std::vector<std::uint32_t> offsets;
    for (std::uint32_t at = 0; at < text_.size();) {
        const auto [character, length] = decode(text_, at);
        decoded.push_back(character);
        offsets.push_back(at);
        at += length;
    }
    offsets.push_back(static_cast<std::uint32_t>(text_.size()));
    std::vector<std::uint8_t> bounds(decoded.size() + 1);
    find_words(decoded, bounds);
    auto at = static_cast<std::size_t>(std::ranges::lower_bound(offsets, offset) - offsets.begin());
    at = std::min(at, decoded.size());
    // Skips what is between words, and then one word.
    for (bool word = false; forward ? at < decoded.size() : at > 0;) {
        word |= is_word_character(decoded[forward ? at : at - 1]);
        forward ? ++at : --at;
        if (word && (bounds[at] & boundary::word) != 0)
            break;
    }
    return offsets[at];
}

std::size_t FinishedLayout::moved(std::size_t offset, Move move) const {
    const auto number = line_of(offset);
    const auto &line = lines_[number];
    const bool to_right = move == Move::right || move == Move::word_right;
    const bool right_to_left = (line.level & 1) != 0;
    const bool forward = to_right != right_to_left;
    if (move == Move::word_left || move == Move::word_right)
        return word_from(std::min(offset, text_.size()), forward);

    auto places = stops(line);
    const auto after = std::ranges::upper_bound(places, offset, {}, &Stop::offset);
    const auto current = after == places.begin() ? *after : *(after - 1);
    switch (move) {
    case Move::line_start:
        return places.front().offset;
    case Move::line_end:
        return places.back().offset;
    case Move::up:
        return number == 0 ? 0 : offset_at({current.x, lines_[number - 1].top});
    case Move::down:
        return number + 1 == lines_.size() ? places.back().offset
                                           : offset_at({current.x, lines_[number + 1].top});
    default:
        break;
    }

    const auto sort = [](std::vector<Stop> &list, bool right_to_left) {
        std::ranges::sort(list, [&](const Stop &a, const Stop &b) {
            if (a.x != b.x)
                return a.x < b.x;
            return right_to_left ? a.offset > b.offset : a.offset < b.offset;
        });
    };
    sort(places, right_to_left);
    const auto at = static_cast<std::size_t>(
        std::ranges::find(places, current.offset, &Stop::offset) - places.begin());
    if (to_right ? at + 1 < places.size() : at > 0)
        return places[to_right ? at + 1 : at - 1].offset;
    if (forward)
        return number + 1 < lines_.size() ? lines_[number + 1].begin : current.offset;
    if (number == 0)
        return current.offset;
    // The line before is entered at its other side, which is not always where its
    // text ends if it has both directions.
    const auto &before = lines_[number - 1];
    auto others = stops(before);
    if (((before.level & 1) != 0) != right_to_left)
        return others.back().offset;
    sort(others, right_to_left);
    return to_right ? others.front().offset : others.back().offset;
}

} // namespace minnow::text
