#include "text/bidi.hpp"

#include "text/unicode_data.hpp"

#include <algorithm>
#include <array>
#include <limits>
#include <numeric>
#include <optional>
#include <utility>
#include <vector>

namespace minnow::text {
namespace {

using data::BidiClass;
using data::Properties;
using enum data::BidiClass;

template <typename... Classes> constexpr std::uint32_t set(Classes... classes) noexcept {
    return ((std::uint32_t{1} << static_cast<unsigned>(classes)) | ...);
}
constexpr bool in(BidiClass value, std::uint32_t classes) noexcept {
    return classes >> static_cast<unsigned>(value) & 1;
}

constexpr std::uint32_t isolates = set(left_isolate, right_isolate, first_strong_isolate);
constexpr std::uint32_t embeddings =
    set(left_embedding, left_override, right_embedding, right_override);
constexpr std::uint32_t removed = embeddings | set(pop_format, boundary_neutral); // rule X9
constexpr std::uint32_t neutral_classes =
    isolates | set(pop_isolate, paragraph_separator, segment_separator, white_space, other_neutral);
// Without any of these, everything in a left-to-right paragraph has level 0.
constexpr std::uint32_t needs_levels =
    isolates | embeddings | set(right, arabic_letter, arabic_number);

constexpr std::uint8_t deepest = 125;
constexpr std::uint32_t none = std::numeric_limits<std::uint32_t>::max();

constexpr BidiClass direction_of(std::uint8_t level) noexcept {
    return level & 1 ? right : left;
}

BidiClass class_of(char32_t character) noexcept {
    return Properties(character).bidi();
}

// Numbers count as right to left next to neutral characters.
std::optional<BidiClass> strong_class(BidiClass value) noexcept {
    if (value == left)
        return left;
    if (in(value, set(right, european_number, arabic_number)))
        return right;
    return {};
}

} // namespace

struct Bidi::Work {
    // Characters next to each other with the same level, without removed ones. Runs that are
    // interrupted by an isolate belong together and form a sequence (definition BD13).
    struct Run {
        std::uint32_t begin, last;
        std::uint32_t next = none;
        std::uint8_t level;
        bool continues = false; // an earlier run
    };
    struct Pair {
        std::uint32_t open, close;
        std::uint8_t inside; // has 1: left, 2: right
    };

    std::vector<BidiClass> classes;
    // For the start of an isolate where it ends, and the other way round.
    std::vector<std::uint32_t> partners;
    std::vector<Run> runs;
    // The sequence that is being resolved.
    std::vector<std::uint32_t> positions;
    std::vector<BidiClass> types;
    std::vector<Pair> pairs;

    void match_isolates();
    std::optional<std::uint8_t> first_strong(std::size_t begin, std::size_t end) const noexcept;
    void find_explicit_levels(std::uint8_t paragraph, std::span<std::uint8_t> levels) noexcept;
    void find_runs(std::span<const char32_t> text, std::span<const std::uint8_t> levels);
    void resolve_sequence(std::span<const char32_t> text, std::size_t first, std::uint8_t paragraph,
                          std::span<std::uint8_t> levels);
    void resolve_weak(BidiClass before) noexcept;
    void find_brackets(std::span<const char32_t> text);
    void resolve_brackets(std::span<const char32_t> text, BidiClass before,
                          BidiClass embedding) noexcept;
    void resolve_neutral(BidiClass before, BidiClass after, BidiClass embedding) noexcept;
};

// Definition BD9.
void Bidi::Work::match_isolates() {
    partners.assign(classes.size(), none);
    std::uint32_t open = none; // each open one names the one around it
    for (std::uint32_t i = 0; i < classes.size(); ++i) {
        if (in(classes[i], isolates)) {
            partners[i] = open;
            open = i;
        } else if (classes[i] == pop_isolate && open != none) {
            const std::uint32_t around = partners[open];
            partners[open] = i;
            partners[i] = open;
            open = around;
        }
    }
    while (open != none)
        open = std::exchange(partners[open], none);
}

// Rule P2, for a paragraph or an isolate.
std::optional<std::uint8_t> Bidi::Work::first_strong(std::size_t begin,
                                                     std::size_t end) const noexcept {
    for (std::size_t i = begin; i < end; ++i) {
        if (classes[i] == left)
            return 0;
        if (in(classes[i], set(right, arabic_letter)))
            return 1;
        if (in(classes[i], isolates)) {
            if (partners[i] == none)
                break;
            i = partners[i];
        }
    }
    return {};
}

// Rules X1 to X8. Removed characters become boundary_neutral.
void Bidi::Work::find_explicit_levels(std::uint8_t paragraph,
                                      std::span<std::uint8_t> levels) noexcept {
    struct Embedding {
        std::uint8_t level;
        BidiClass forced; // other_neutral: nothing
        bool isolate;
    };
    std::array<Embedding, deepest + 2> stack;
    stack[0] = {paragraph, other_neutral, false};
    std::size_t top = 0;
    std::size_t skipped_isolates = 0, skipped_embeddings = 0, open_isolates = 0;

    const auto enter = [&](bool to_right, BidiClass forced, bool isolate) {
        const auto level = static_cast<std::uint8_t>(to_right ? (stack[top].level + 1) | 1
                                                              : (stack[top].level + 2) & ~1);
        if (level > deepest || skipped_isolates || skipped_embeddings)
            return false;
        stack[++top] = {level, forced, isolate};
        return true;
    };
    const auto place = [&](std::size_t i) {
        levels[i] = stack[top].level;
        if (stack[top].forced != other_neutral)
            classes[i] = stack[top].forced;
    };

    for (std::size_t i = 0; i < classes.size(); ++i) {
        const BidiClass now = classes[i];
        if (in(now, embeddings)) {
            const bool to_right = in(now, set(right_embedding, right_override));
            const BidiClass forced = now == right_override  ? right
                                     : now == left_override ? left
                                                            : other_neutral;
            if (!enter(to_right, forced, false) && !skipped_isolates)
                ++skipped_embeddings;
            classes[i] = boundary_neutral;
        } else if (in(now, isolates)) {
            const bool to_right =
                now == right_isolate ||
                (now == first_strong_isolate &&
                 first_strong(i + 1, std::min<std::size_t>(partners[i], classes.size()))
                         .value_or(0) == 1);
            place(i);
            if (enter(to_right, other_neutral, true))
                ++open_isolates;
            else
                ++skipped_isolates;
        } else if (now == pop_isolate) {
            if (skipped_isolates) {
                --skipped_isolates;
            } else if (open_isolates) {
                skipped_embeddings = 0;
                while (!stack[top].isolate)
                    --top;
                --top;
                --open_isolates;
            }
            place(i);
        } else if (now == pop_format) {
            if (!skipped_isolates) {
                if (skipped_embeddings)
                    --skipped_embeddings;
                else if (top > 0 && !stack[top].isolate)
                    --top;
            }
            classes[i] = boundary_neutral;
        } else if (now == paragraph_separator) {
            top = skipped_isolates = skipped_embeddings = open_isolates = 0;
            levels[i] = paragraph;
        } else if (now != boundary_neutral) {
            place(i);
        }
    }
}

void Bidi::Work::find_runs(std::span<const char32_t> text, std::span<const std::uint8_t> levels) {
    runs.clear();
    for (std::uint32_t i = 0; i < classes.size(); ++i) {
        if (classes[i] == boundary_neutral)
            continue;
        if (!runs.empty() && runs.back().level == levels[i]) {
            runs.back().last = i;
            continue;
        }
        const auto number = static_cast<std::uint32_t>(runs.size());
        if (!partners.empty()) {
            if (number > 0 && in(class_of(text[runs.back().last]), isolates))
                partners[runs.back().last] = number - 1;
            if (class_of(text[i]) == pop_isolate && partners[i] != none) {
                const std::uint32_t start = partners[partners[i]];
                if (start < number && runs[start].last == partners[i] &&
                    runs[start].level == levels[i]) {
                    runs[start].next = number;
                    runs.push_back({i, i, none, levels[i], true});
                    continue;
                }
            }
        }
        runs.push_back({i, i, none, levels[i], false});
    }
}

// Rules W1 to W7.
void Bidi::Work::resolve_weak(BidiClass before) noexcept {
    BidiClass previous = before, strong = before;
    for (BidiClass &type : types) {
        if (type == nonspacing_mark) { // W1
            type = in(previous, isolates | set(pop_isolate)) ? other_neutral : previous;
            continue;
        }
        if (type == european_number && strong == arabic_letter) // W2
            type = arabic_number;
        if (in(type, set(left, right, arabic_letter)))
            strong = type;
        previous = type;
    }

    previous = strong = before;
    for (std::size_t i = 0; i < types.size(); ++i) {
        BidiClass &type = types[i];
        const BidiClass next = i + 1 < types.size() ? types[i + 1] : other_neutral;
        if (type == arabic_letter) { // W3
            type = right;
        } else if (type == european_separator) { // W4, W6
            const bool between = previous == european_number && next == european_number;
            type = between ? european_number : other_neutral;
        } else if (type == common_separator) {
            const bool between = previous == next && in(next, set(european_number, arabic_number));
            type = between ? next : other_neutral;
        } else if (type == european_terminator) { // W5, W6
            std::size_t end = i + 1;
            while (end < types.size() && types[end] == european_terminator)
                ++end;
            const bool beside = previous == european_number ||
                                (end < types.size() && types[end] == european_number);
            const BidiClass result = !beside          ? other_neutral
                                     : strong == left ? left // W7
                                                      : european_number;
            std::ranges::fill(std::span(types).subspan(i, end - i), result);
            previous = european_terminator;
            i = end - 1;
            continue;
        }
        previous = type;
        if (in(type, set(left, right)))
            strong = type;
        else if (type == european_number && strong == left) // W7
            type = left;
    }
}

// Definition BD16. The pairs are sorted by where they open. An unmatched one ends where it opens.
void Bidi::Work::find_brackets(std::span<const char32_t> text) {
    struct Open {
        std::uint16_t closing;
        std::uint8_t inside;
        std::uint32_t pair;
    };
    std::array<Open, 63> stack;
    std::size_t depth = 0;
    pairs.clear();
    for (std::uint32_t i = 0; i < types.size(); ++i) {
        if (const auto strong = strong_class(types[i]); strong && depth > 0)
            stack[depth - 1].inside |= *strong == left ? 1 : 2;
        if (types[i] != other_neutral)
            continue;
        const char32_t character = text[positions[i]];
        const data::Bracket kind = Properties(character).bracket();
        if (kind == data::Bracket::none)
            continue;
        const std::uint16_t closing = std::ranges::lower_bound(data::bracket_pairs, character, {},
                                                               &data::BracketPair::bracket)
                                          ->closing;
        if (kind == data::Bracket::open) {
            if (depth == stack.size()) {
                pairs.clear();
                return;
            }
            stack[depth++] = {closing, 0, static_cast<std::uint32_t>(pairs.size())};
            pairs.push_back({i, i, 0});
            continue;
        }
        std::size_t match = depth;
        while (match > 0 && stack[match - 1].closing != closing)
            --match;
        if (match == 0)
            continue;
        std::uint8_t inside = 0;
        while (depth >= match)
            inside |= stack[--depth].inside;
        pairs[stack[depth].pair].close = i;
        pairs[stack[depth].pair].inside = inside;
        if (depth > 0)
            stack[depth - 1].inside |= inside;
    }
}

// Rule N0.
void Bidi::Work::resolve_brackets(std::span<const char32_t> text, BidiClass before,
                                  BidiClass embedding) noexcept {
    const auto change = [&](std::size_t i, BidiClass type) {
        types[i] = type;
        while (++i < types.size() && class_of(text[positions[i]]) == nonspacing_mark)
            types[i] = type;
    };
    BidiClass context = before;
    std::size_t place = 0;
    for (const Pair &pair : pairs) {
        for (; place < pair.open; ++place)
            context = strong_class(types[place]).value_or(context);
        if (pair.close == pair.open || pair.inside == 0)
            continue;
        const std::uint8_t same = embedding == left ? 1 : 2;
        const BidiClass type = pair.inside & same ? embedding : context;
        change(pair.open, type);
        change(pair.close, type);
    }
}

// Rules N1 and N2.
void Bidi::Work::resolve_neutral(BidiClass before, BidiClass after, BidiClass embedding) noexcept {
    BidiClass previous = before;
    for (std::size_t i = 0; i < types.size(); ++i) {
        if (!in(types[i], neutral_classes)) {
            previous = strong_class(types[i]).value_or(previous);
            continue;
        }
        std::size_t end = i + 1;
        while (end < types.size() && in(types[end], neutral_classes))
            ++end;
        const BidiClass next =
            end < types.size() ? strong_class(types[end]).value_or(after) : after;
        std::ranges::fill(std::span(types).subspan(i, end - i),
                          previous == next ? previous : embedding);
        i = end - 1;
    }
}

void Bidi::Work::resolve_sequence(std::span<const char32_t> text, std::size_t first,
                                  std::uint8_t paragraph, std::span<std::uint8_t> levels) {
    const std::uint8_t level = runs[first].level;
    types.clear();
    positions.clear();
    std::size_t last = first;
    for (std::size_t run = first; run != none; run = runs[run].next) {
        for (std::uint32_t i = runs[run].begin; i <= runs[run].last; ++i) {
            if (classes[i] != boundary_neutral) {
                positions.push_back(i);
                types.push_back(classes[i]);
            }
        }
        last = run;
    }
    const std::uint8_t level_before = first > 0 ? runs[first - 1].level : paragraph;
    const bool open = in(class_of(text[runs[last].last]), isolates);
    const std::uint8_t level_after =
        !open && last + 1 < runs.size() ? runs[last + 1].level : paragraph;
    const BidiClass before = direction_of(std::max(level, level_before));
    const BidiClass after = direction_of(std::max(level, level_after));
    const BidiClass embedding = direction_of(level);

    resolve_weak(before);
    find_brackets(text);
    resolve_brackets(text, before, embedding);
    resolve_neutral(before, after, embedding);
    for (std::size_t i = 0; i < types.size(); ++i) { // I1, I2
        int raise = types[i] == right ? 1 : types[i] == left ? 0 : 2;
        if (level & 1)
            raise = types[i] == right ? 0 : 1;
        levels[positions[i]] = static_cast<std::uint8_t>(level + raise);
    }
}

Bidi::Bidi() noexcept = default;
Bidi::~Bidi() = default;
Bidi::Bidi(Bidi &&) noexcept = default;
Bidi &Bidi::operator=(Bidi &&) noexcept = default;

void Bidi::release() noexcept {
    work_.reset();
}

std::uint8_t Bidi::levels(std::span<const char32_t> text, Direction direction, std::uint8_t neutral,
                          std::span<std::uint8_t> levels) {
    if (!work_)
        work_ = std::make_unique<Work>();
    Work &work = *work_;
    work.classes.resize(text.size());
    std::uint32_t found = 0;
    for (std::size_t i = 0; i < text.size(); ++i) {
        work.classes[i] = class_of(text[i]);
        found |= set(work.classes[i]);
    }
    work.partners.clear();
    if (found & isolates)
        work.match_isolates();

    std::uint8_t paragraph = direction == Direction::right_to_left ? 1 : 0;
    if (direction == Direction::automatic)
        paragraph = work.first_strong(0, text.size()).value_or(neutral);
    if (paragraph == 0 && !(found & needs_levels)) {
        std::ranges::fill(levels, std::uint8_t{0});
        return paragraph;
    }

    work.find_explicit_levels(paragraph, levels);
    work.find_runs(text, levels);
    for (std::size_t run = 0; run < work.runs.size(); ++run)
        if (!work.runs[run].continues)
            work.resolve_sequence(text, run, paragraph, levels);
    // Removed characters stay with what is before them.
    for (std::size_t i = 0; i < text.size(); ++i)
        if (work.classes[i] == boundary_neutral)
            levels[i] = i > 0 ? levels[i - 1] : paragraph;
    return paragraph;
}

bool needs_bidi(std::span<const char32_t> text) noexcept {
    // The first right-to-left letters are the Hebrew ones.
    return std::ranges::any_of(text, [](char32_t character) {
        return character >= 0x590 && in(class_of(character), needs_levels);
    });
}

void reset_trailing_levels(std::span<const char32_t> line, std::uint8_t paragraph_level,
                           std::span<std::uint8_t> levels) noexcept {
    const auto reset = [&](std::size_t begin, std::size_t end) {
        std::ranges::fill(levels.subspan(begin, end - begin), paragraph_level);
    };
    std::size_t begin = 0; // of the spaces before i
    for (std::size_t i = 0; i < line.size(); ++i) {
        const BidiClass now = class_of(line[i]);
        if (in(now, set(segment_separator, paragraph_separator)))
            reset(begin, i + 1);
        if (!in(now, isolates | removed | set(pop_isolate, white_space)))
            begin = i + 1;
    }
    reset(begin, line.size());
}

void visual_order(std::span<const std::uint8_t> run_levels,
                  std::span<std::uint32_t> order) noexcept {
    std::iota(order.begin(), order.end(), std::uint32_t{0});
    std::uint8_t highest = 0, lowest_odd = 255;
    for (const std::uint8_t level : run_levels) {
        highest = std::max(highest, level);
        if (level & 1)
            lowest_odd = std::min(lowest_odd, level);
    }
    for (int level = highest; level >= lowest_odd; --level) {
        for (std::size_t begin = 0; begin < run_levels.size(); ++begin) {
            std::size_t end = begin;
            while (end < run_levels.size() && run_levels[end] >= level)
                ++end;
            std::ranges::reverse(order.subspan(begin, end - begin));
            begin = end;
        }
    }
}

} // namespace minnow::text
