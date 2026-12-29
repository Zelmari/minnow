#include "ui/value.hpp"

#include "base/short_text.hpp"
#include "ui/props.hpp"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdlib>
#include <cstring>
#include <new>
#include <type_traits>
#include <utility>

namespace minnow::ui {

// A block starts with a head for each kind, followed by a list of items. Both
// are plain memory, so blocks can be freed without knowing more, and compared
// unless they have parts, which point into their own block.
struct Value::Block {
    mutable std::uint32_t users = 1;
    std::uint32_t size = 0;

    std::byte *data() noexcept { return reinterpret_cast<std::byte *>(this + 1); }
    const std::byte *data() const noexcept { return reinterpret_cast<const std::byte *>(this + 1); }
};

namespace {

struct PartsHead {
    std::uint32_t count;
    std::uint32_t text_size;
};
static_assert(std::is_trivially_copyable_v<StyledPart> && alignof(StyledPart) <= 8);

struct GradientHead {
    std::uint32_t kind;
    float angle;
};

constexpr std::size_t block_limit = std::size_t{16} << 20;

// Solves x(t) = time for a cubic curve through 0 and 1, then returns y(t).
float curve(float a, float b, float t) noexcept {
    return ((1 - 3 * b + 3 * a) * t + (3 * b - 6 * a)) * t * t + 3 * a * t;
}

} // namespace

float Easing::at(float time) const noexcept {
    if (!(time > 0)) {
        return 0;
    }
    if (time >= 1) {
        return 1;
    }
    const float a = std::clamp(x1, 0.F, 1.F);
    const float b = std::clamp(x2, 0.F, 1.F);
    float low = 0;
    float high = 1;
    float t = time;
    for (int i = 0; i < 20; ++i) {
        const float x = curve(a, b, t);
        if (std::abs(x - time) < 1e-5F) {
            break;
        }
        (x < time ? low : high) = t;
        t = (low + high) / 2;
    }
    return curve(y1, y2, t);
}

const Easing *easing::find(std::string_view name) noexcept {
    static constexpr std::pair<ShortText<11>, Easing> names[] = {
        {"linear", linear},           {"ease", ease}, {"ease_in", ease_in}, {"ease_out", ease_out},
        {"ease_in_out", ease_in_out},
    };
    for (const auto &[known, curve] : names) {
        if (known == name) {
            return &curve;
        }
    }
    return nullptr;
}

Value Value::make(Kind kind, const void *head, std::size_t head_size, const void *items,
                  std::size_t items_size) {
    items_size = std::min(items_size, block_limit);
    const std::size_t size = head_size + items_size;
    void *memory = std::malloc(sizeof(Block) + size);
    if (memory == nullptr) {
        throw std::bad_alloc();
    }
    auto *block = new (memory) Block{.users = 1, .size = static_cast<std::uint32_t>(size)};
    if (head_size != 0) {
        std::memcpy(block->data(), head, head_size);
    }
    if (items_size != 0) {
        std::memcpy(block->data() + head_size, items, items_size);
    }
    return Value(kind, {.block = block});
}

Value Value::text(std::string_view text) {
    return make(Kind::text, nullptr, 0, text.data(), text.size());
}

Value Value::edges(const paint::Edges &edges) {
    return make(Kind::edges, nullptr, 0, &edges, sizeof(edges));
}

Value Value::corners(const paint::Corners &corners) {
    return make(Kind::corners, nullptr, 0, &corners, sizeof(corners));
}

Value Value::gradient(paint::Fill::Kind kind, float angle, std::span<const paint::Stop> stops) {
    const GradientHead head{static_cast<std::uint32_t>(kind), angle};
    return make(Kind::gradient, &head, sizeof(head), stops.data(), stops.size_bytes());
}

Value Value::shadows(std::span<const paint::Shadow> shadows) {
    return make(Kind::shadows, nullptr, 0, shadows.data(), shadows.size_bytes());
}

Value Value::transitions(std::span<const Transition> transitions) {
    return make(Kind::transitions, nullptr, 0, transitions.data(), transitions.size_bytes());
}

Value Value::numbers(std::span<const float> numbers) {
    return make(Kind::numbers, nullptr, 0, numbers.data(), numbers.size_bytes());
}

// The head, the parts, the whole text, then the names of fonts and the links.
Value Value::parts(std::string_view text, std::span<const StyledPart> parts) {
    text = text.substr(0, block_limit);
    if (parts.empty()) {
        return Value::text(text);
    }
    parts = parts.first(std::min(parts.size(), block_limit / sizeof(StyledPart)));
    std::size_t room = text.size();
    const auto fits = [&](std::string_view word) { return word.size() <= 4 * block_limit - room; };
    for (const StyledPart &part : parts) {
        room += fits(part.font) ? part.font.size() : 0;
        room += fits(part.link) ? part.link.size() : 0;
    }
    const std::size_t size = sizeof(PartsHead) + parts.size_bytes() + room;
    void *memory = std::malloc(sizeof(Block) + size);
    if (memory == nullptr) {
        throw std::bad_alloc();
    }
    auto *block = new (memory) Block{.users = 1, .size = static_cast<std::uint32_t>(size)};
    new (block->data()) PartsHead{static_cast<std::uint32_t>(parts.size()),
                                  static_cast<std::uint32_t>(text.size())};
    auto *copies = reinterpret_cast<StyledPart *>(block->data() + sizeof(PartsHead));
    auto *bytes = reinterpret_cast<char *>(copies + parts.size());
    room = 0;
    const auto keep = [&](std::string_view word) {
        if (word.empty() || !fits(word)) {
            return std::string_view{};
        }
        std::memcpy(bytes + room, word.data(), word.size());
        return std::string_view(bytes + std::exchange(room, room + word.size()), word.size());
    };
    keep(text);
    const auto tidy = [](std::optional<float> &number, Prop prop) {
        if (number && !std::isfinite(*number)) {
            number.reset();
        } else if (number) {
            number = std::clamp(*number, info(prop).low, info(prop).high);
        }
    };
    std::uint32_t before = 0;
    for (std::size_t i = 0; i < parts.size(); ++i) {
        StyledPart part = parts[i];
        part.end = std::min(part.end, static_cast<std::uint32_t>(text.size()));
        part.begin = std::clamp(part.begin, before, std::max(before, part.end));
        before = part.end = std::max(part.begin, part.end);
        tidy(part.size, Prop::size);
        tidy(part.letter_spacing, Prop::letter_spacing);
        tidy(part.weight, Prop::weight);
        if (part.cursor && choice_name(Choices::Cursor, *part.cursor).empty()) {
            part.cursor.reset();
        }
        part.font = keep(part.font);
        part.link = keep(part.link);
        new (copies + i) StyledPart(part);
    }
    return Value(Kind::parts, {.block = block});
}

Value Value::inputs(std::span<const ShaderInput> inputs) {
    return make(Kind::inputs, nullptr, 0, inputs.data(), inputs.size_bytes());
}

bool Value::operator==(const Value &other) const noexcept {
    if (kind_ != other.kind_) {
        return false;
    }
    switch (kind_) {
    case Kind::none:
    case Kind::automatic:
        return true;
    case Kind::number:
    case Kind::percent:
        return data_.number == other.data_.number;
    case Kind::color:
        return data_.color == other.data_.color;
    case Kind::boolean:
    case Kind::choice:
    case Kind::callback:
        return data_.index == other.data_.index;
    case Kind::parts:
        return data_.block == other.data_.block ||
               (text() == other.text() && std::ranges::equal(parts(), other.parts()));
    default:
        return data_.block == other.data_.block ||
               (data_.block->size == other.data_.block->size &&
                std::memcmp(data_.block->data(), other.data_.block->data(), data_.block->size) ==
                    0);
    }
}

template <typename T> std::span<const T> Value::items(Kind kind) const noexcept {
    if (kind_ != kind) {
        return {};
    }
    return {reinterpret_cast<const T *>(data_.block->data()), data_.block->size / sizeof(T)};
}

std::string_view Value::text() const noexcept {
    if (kind_ == Kind::parts) {
        const auto *head = reinterpret_cast<const PartsHead *>(data_.block->data());
        const auto *end = parts().data() + head->count;
        return {reinterpret_cast<const char *>(end), head->text_size};
    }
    const auto bytes = items<char>(Kind::text);
    return {bytes.data(), bytes.size()};
}

paint::Edges Value::edges() const noexcept {
    if (const auto edges = items<paint::Edges>(Kind::edges); !edges.empty()) {
        return edges.front();
    }
    const float all = number();
    return {all, all, all, all};
}

paint::Corners Value::corners() const noexcept {
    if (const auto corners = items<paint::Corners>(Kind::corners); !corners.empty()) {
        return corners.front();
    }
    const float all = number();
    return {all, all, all, all};
}

std::span<const paint::Shadow> Value::shadows() const noexcept {
    return items<paint::Shadow>(Kind::shadows);
}

std::span<const Transition> Value::transitions() const noexcept {
    return items<Transition>(Kind::transitions);
}

std::span<const float> Value::numbers() const noexcept {
    return items<float>(Kind::numbers);
}

std::span<const StyledPart> Value::parts() const noexcept {
    if (kind_ != Kind::parts) {
        return {};
    }
    const auto *head = reinterpret_cast<const PartsHead *>(data_.block->data());
    return {reinterpret_cast<const StyledPart *>(head + 1), head->count};
}

std::span<const ShaderInput> Value::inputs() const noexcept {
    return items<ShaderInput>(Kind::inputs);
}

paint::Fill Value::fill() const noexcept {
    paint::Fill fill;
    if (kind_ == Kind::color) {
        fill.kind = data_.color.alpha != 0 ? paint::Fill::Kind::solid : paint::Fill::Kind::none;
        fill.color = data_.color;
    } else if (kind_ == Kind::gradient) {
        GradientHead head;
        std::memcpy(&head, data_.block->data(), sizeof(head));
        fill.kind = static_cast<paint::Fill::Kind>(head.kind);
        fill.angle = head.angle;
        fill.stops = {
            reinterpret_cast<const paint::Stop *>(data_.block->data() + sizeof(GradientHead)),
            (data_.block->size - sizeof(GradientHead)) / sizeof(paint::Stop)};
    }
    return fill;
}

void Value::retain() const noexcept {
    ++data_.block->users;
}

void Value::release() const noexcept {
    if (--data_.block->users == 0) {
        std::free(const_cast<Block *>(data_.block));
    }
}

void Value::swap(Value &other) noexcept {
    std::swap(kind_, other.kind_);
    std::swap(prop_, other.prop_);
    std::swap(state_, other.state_);
    std::swap(data_, other.data_);
}

} // namespace minnow::ui
