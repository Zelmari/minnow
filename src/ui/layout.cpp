#include "ui/parts.hpp"
#include "ui/tree.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <utility>
#include <vector>

namespace minnow::ui {
namespace {

using Kind = Value::Kind;

constexpr float undefined = YGUndefined;

// Up to here, a float holds every whole pixel.
constexpr float most_pixels = 1 << 24;

float finite(float value) noexcept {
    return std::isfinite(value) ? std::clamp(value, -most_pixels, most_pixels) : 0;
}

YGAlign align_of(const Value &value) noexcept {
    switch (value.choice<Align>()) {
    case Align::stretch:
        return YGAlignStretch;
    case Align::start:
        return YGAlignFlexStart;
    case Align::center:
        return YGAlignCenter;
    case Align::end:
        return YGAlignFlexEnd;
    case Align::baseline:
        return YGAlignBaseline;
    }
    return YGAlignStretch;
}

YGJustify justify_of(const Value &value) noexcept {
    switch (value.choice<Justify>()) {
    case Justify::start:
        return YGJustifyFlexStart;
    case Justify::center:
        return YGJustifyCenter;
    case Justify::end:
        return YGJustifyFlexEnd;
    case Justify::space_between:
        return YGJustifySpaceBetween;
    case Justify::space_around:
        return YGJustifySpaceAround;
    case Justify::space_evenly:
        return YGJustifySpaceEvenly;
    }
    return YGJustifyFlexStart;
}

bool wraps(const Value &value) noexcept {
    return value.boolean() || (value.kind() == Kind::choice && value.choice<Wrap>() != Wrap::none);
}

text::Wrap text_wrap(const Value &value) noexcept {
    if (value.kind() == Kind::choice) {
        return static_cast<text::Wrap>(value.index());
    }
    return value.boolean() ? text::Wrap::word : text::Wrap::none;
}

struct Side {
    YGEdge edge;
    float paint::Edges::*value;
};
constexpr std::array<Side, 4> sides{{{YGEdgeTop, &paint::Edges::top},
                                     {YGEdgeRight, &paint::Edges::right},
                                     {YGEdgeBottom, &paint::Edges::bottom},
                                     {YGEdgeLeft, &paint::Edges::left}}};

// The layout sizes that a row or a column gives to its children.
bool is_row(const Node &node) noexcept {
    return node.type() == Type::row || node.type() == Type::button ||
           (node.type() == Type::scroll && node.get(Prop::horizontal).boolean());
}

bool has_percent_padding(const Node &node) noexcept {
    constexpr Prop paddings[] = {Prop::padding, Prop::padding_top, Prop::padding_right,
                                 Prop::padding_bottom, Prop::padding_left};
    return std::ranges::any_of(paddings,
                               [&](Prop prop) { return node.get(prop).kind() == Kind::percent; });
}

} // namespace

text::Align text_alignment(const Node &node) noexcept {
    if (node.type() != Type::button) {
        return static_cast<text::Align>(node.get(Prop::text_align).index());
    }
    switch (node.get(Prop::justify).choice<Justify>()) {
    case Justify::start:
    case Justify::space_between:
        return text::Align::start;
    case Justify::end:
        return text::Align::end;
    default:
        return text::Align::center;
    }
}

// What Yoga calls.
struct Yoga {
    static YGSize measure(YGNodeConstRef yoga, float width, YGMeasureMode width_mode, float height,
                          YGMeasureMode height_mode) noexcept {
        try {
            Node &node = *static_cast<Node *>(YGNodeGetContext(yoga));
            Tree &tree = *node.tree_;
            const paint::Point size =
                node.has(flag::stacked)
                    ? stack_size(tree, node, width, width_mode, height, height_mode)
                    : size_of(tree, node, width, width_mode, height, height_mode);
            const auto limit = [](float wanted, float room, YGMeasureMode mode) {
                return mode == YGMeasureModeExactly  ? room
                       : mode == YGMeasureModeAtMost ? std::fmin(wanted, room)
                                                     : wanted;
            };
            return {limit(finite(size.x), width, width_mode),
                    limit(finite(size.y), height, height_mode)};
        } catch (...) {
            return {0, 0};
        }
    }

    static float baseline(YGNodeConstRef yoga, float width, float height) noexcept {
        try {
            Node &node = *static_cast<Node *>(YGNodeGetContext(yoga));
            Tree &tree = *node.tree_;
            const float top =
                YGNodeLayoutGetPadding(yoga, YGEdgeTop) + YGNodeLayoutGetBorder(yoga, YGEdgeTop);
            const float left = YGNodeLayoutGetPadding(yoga, YGEdgeLeft) +
                               YGNodeLayoutGetBorder(yoga, YGEdgeLeft) +
                               YGNodeLayoutGetPadding(yoga, YGEdgeRight) +
                               YGNodeLayoutGetBorder(yoga, YGEdgeRight);
            if (node.type_ == Type::entry) {
                const auto text = tree.context_.text().layout("x", tree.text_style(node), {});
                return finite(top + text->baseline());
            }
            return finite(top + tree.measure_text(node, std::fmax(width - left, 1.F)).baseline);
        } catch (...) {
            return height;
        }
    }

    // A child of a stack got dirty. Its holder is not part of the same tree of
    // Yoga nodes, so the box has to be told.
    static void dirtied(YGNodeConstRef holder) noexcept {
        Node &node = *static_cast<Node *>(YGNodeGetContext(holder));
        if (!node.part<StackPart>().busy && node.yoga_ != nullptr) {
            YGNodeMarkDirty(node.yoga_);
        }
    }

    // How large content without children wants to be, in real pixels.
    static paint::Point size_of(Tree &tree, Node &node, float width, YGMeasureMode width_mode,
                                float height, YGMeasureMode height_mode) {
        const float scale = tree.scale_;
        const auto number = [&](Prop prop) { return node.get(prop).number() * scale; };
        switch (node.type_) {
        case Type::text:
        case Type::button: {
            const TextPart &text =
                tree.measure_text(node, width_mode == YGMeasureModeUndefined ? undefined : width);
            // Whole pixels, so that rounding never takes away room from a letter.
            return {std::ceil(text.width - 1.F / 64), std::ceil(text.height - 1.F / 64)};
        }
        case Type::icon:
            return {number(Prop::size), number(Prop::size)};
        case Type::image: {
            if (!node.part<PicturePart>().asked) {
                tree.request_picture(node);
            }
            const auto &picture = node.part<PicturePart>().picture;
            const paint::Point natural =
                picture != nullptr ? picture->natural_size() : paint::Point{};
            if (!(natural.x > 0) || !(natural.y > 0)) {
                return {};
            }
            // Keeps its shape if only one side is given.
            const bool wide = width_mode == YGMeasureModeExactly;
            const bool tall = height_mode == YGMeasureModeExactly;
            if (wide && !tall) {
                return {width, width * natural.y / natural.x};
            }
            if (tall && !wide) {
                return {height * natural.x / natural.y, height};
            }
            const float shrink =
                width_mode == YGMeasureModeAtMost ? std::fmin(width / (natural.x * scale), 1.F) : 1;
            return {natural.x * scale * shrink, natural.y * scale * shrink};
        }
        case Type::slider:
        case Type::progress: {
            const float across = std::fmax(
                number(Prop::thickness), node.type_ == Type::slider ? number(Prop::knob_size) : 0);
            return node.get(Prop::vertical).boolean()
                       ? paint::Point{across, number(Prop::natural_height)}
                       : paint::Point{number(Prop::natural_width), across};
        }
        case Type::switch_:
        case Type::ring:
        case Type::graph:
            return {number(Prop::natural_width), number(Prop::natural_height)};
        case Type::entry: {
            const auto text = tree.context_.text().layout("x", tree.text_style(node), {});
            return {number(Prop::natural_width), std::ceil(text->height() - 1.F / 64)};
        }
        case Type::separator: {
            const float line = tree.border(node.get(Prop::thickness).number());
            return {line, line};
        }
        case Type::list: {
            auto &list = node.part<ListPart>();
            list.natural = static_cast<float>(list.length(node)) * scale;
            return {0, list.natural};
        }
        default:
            return {};
        }
    }

    // As large as the largest child.
    static paint::Point stack_size(Tree &tree, Node &node, float width, YGMeasureMode width_mode,
                                   float height, YGMeasureMode height_mode) {
        auto &stack = node.part<StackPart>();
        const auto extra = [&](YGEdge a, YGEdge b) {
            return YGNodeLayoutGetPadding(node.yoga_, a) + YGNodeLayoutGetPadding(node.yoga_, b) +
                   YGNodeLayoutGetBorder(node.yoga_, a) + YGNodeLayoutGetBorder(node.yoga_, b);
        };
        const float across = extra(YGEdgeLeft, YGEdgeRight);
        const float down = extra(YGEdgeTop, YGEdgeBottom);
        paint::Point size;
        stack.busy = true;
        for (const YGNodeRef holder : stack.holders) {
            pad(node, holder);
            const auto room = [](float value, YGMeasureMode mode, YGMeasureMode wanted) {
                return mode == wanted ? value : undefined;
            };
            YGNodeStyleSetWidth(holder, room(width + across, width_mode, YGMeasureModeExactly));
            YGNodeStyleSetHeight(holder, room(height + down, height_mode, YGMeasureModeExactly));
            YGNodeStyleSetMaxWidth(holder, room(width + across, width_mode, YGMeasureModeAtMost));
            YGNodeStyleSetMaxHeight(holder, room(height + down, height_mode, YGMeasureModeAtMost));
            YGNodeCalculateLayout(holder, undefined, undefined, YGDirectionLTR);
            size.x = std::fmax(size.x, YGNodeLayoutGetWidth(holder) - across);
            size.y = std::fmax(size.y, YGNodeLayoutGetHeight(holder) - down);
        }
        stack.busy = false;
        static_cast<void>(tree);
        return size;
    }

    // Gives a holder the same room inside as the box has.
    static void pad(const Node &node, YGNodeRef holder) {
        for (const Side &side : sides) {
            YGNodeStyleSetPadding(holder, side.edge, YGNodeLayoutGetPadding(node.yoga_, side.edge));
            YGNodeStyleSetBorder(holder, side.edge, YGNodeLayoutGetBorder(node.yoga_, side.edge));
        }
        YGNodeStyleSetAlignItems(holder, align_of(node.get(Prop::align)));
        YGNodeStyleSetJustifyContent(holder, justify_of(node.get(Prop::justify)));
    }
};

// --- Text ---

// Whether the element shows its own `text`. A button with children does not.
bool Tree::uses_text(const Node &node) const noexcept {
    return node.type_ == Type::text || (node.type_ == Type::button && node.yoga_ != nullptr &&
                                        YGNodeHasMeasureFunc(node.yoga_));
}

text::Style Tree::text_style(const Node &node) const {
    text::Style style;
    if (const std::string_view family = node.get(Prop::font).text(); !family.empty()) {
        style.family = family;
    }
    style.size = node.get(Prop::size).number() * scale_;
    style.weight = static_cast<int>(node.get(Prop::weight).number());
    style.italic = node.get(Prop::italic).boolean();
    style.underline = node.get(Prop::underline).boolean();
    style.strikethrough = node.get(Prop::strikethrough).boolean();
    style.letter_spacing = node.get(Prop::letter_spacing).number() * scale_;
    return style;
}

// One for each part, so that they have the same numbers.
std::vector<text::Span> Tree::text_spans(const Node &node, const text::Style &style) const {
    const auto parts = node.get(Prop::text).parts();
    std::vector<text::Span> spans;
    if (parts.empty()) {
        return spans;
    }
    spans.reserve(parts.size());
    const auto links = node.get(Prop::link_style).parts();
    const auto add = [this](text::Span &span, const StyledPart &part) {
        const auto set = [](auto &to, const auto &from) {
            if (from) {
                to = *from;
            }
        };
        if (!part.font.empty()) {
            span.style.family = part.font;
        }
        if (part.size) {
            span.style.size = *part.size * scale_;
        }
        if (part.letter_spacing) {
            span.style.letter_spacing = *part.letter_spacing * scale_;
        }
        if (part.weight) {
            span.style.weight = static_cast<int>(*part.weight);
        }
        set(span.style.italic, part.italic);
        set(span.style.underline, part.underline);
        set(span.style.strikethrough, part.strikethrough);
        set(span.color, part.color);
        set(span.background, part.background);
        span.has_color |= part.color.has_value();
    };
    for (const StyledPart &part : parts) {
        text::Span &span = spans.emplace_back();
        span.begin = part.begin;
        span.end = part.end;
        span.style = style;
        if (!part.link.empty() && !links.empty()) {
            add(span, links.front());
        }
        add(span, part);
    }
    return spans;
}

std::unique_ptr<text::Layout> Tree::make_layout(const Node &node, float width) const {
    text::Options options;
    options.max_width = width;
    options.max_lines = static_cast<int>(node.get(Prop::max_lines).number());
    options.wrap = text_wrap(node.get(Prop::wrap));
    options.shorten = static_cast<text::Shorten>(node.get(Prop::shorten).index());
    options.ellipsis = node.get(Prop::shorten_text).text();
    options.align = text_alignment(node);
    options.line_height = node.get(Prop::line_height).number();
    options.tab_width = node.get(Prop::tab_width).number();
    const text::Style style = text_style(node);
    return context_.text().layout(node.text(), style, options, text_spans(node, style));
}

void Tree::remember(TextPart &text, std::unique_ptr<text::Layout> layout, float limit) const {
    text.layout = std::move(layout);
    text.limit = limit;
    text.width = text.layout->width();
    text.height = text.layout->height();
    text.baseline = text.layout->baseline();
    text.shortened = text.layout->shortened();
    text.one_line = text.layout->lines() <= 1;
    text.measured = true;
    text.ink_stale = true;
}

// The size of the text in this much room. An undefined width means any.
TextPart &Tree::measure_text(Node &node, float width) {
    const float limit = std::isfinite(width) ? std::fmax(std::floor(width + 1.F / 64), 1.F) : 0;
    if (node.part_ == nullptr) {
        node.part_ = std::make_unique<TextPart>();
    }
    auto &text = node.part<TextPart>();
    if (text.measured && text.limit != limit) {
        // It often comes out the same for another width.
        const bool fits = limit == 0 || text.width <= limit;
        const bool whole = !text.shortened && text.one_line;
        const bool narrower = limit != 0 && limit < text.limit && !text.shortened;
        text.measured = fits && (text.limit == 0 || whole || narrower);
    }
    if (!text.measured && (limit == 0 || text_wrap(node.get(Prop::wrap)) == text::Wrap::none)) {
        // Most labels fit, and then they never have to be made again when the
        // room around them changes.
        remember(text, make_layout(node, 0), 0);
        text.measured = limit == 0 || text.width <= limit;
    }
    if (!text.measured) {
        remember(text, make_layout(node, limit), limit);
    }
    return text;
}

// Whether the letters may cover another area than when they were drawn last.
bool Tree::ink_stale(const Node &node) const noexcept {
    if (!uses_text(node)) {
        return false;
    }
    if (node.part_ == nullptr) {
        return true;
    }
    const auto &text = node.part<TextPart>();
    return text.ink_stale || text.ink_width != node.box_.width ||
           text.ink_height != node.box_.height;
}

// The text or its font changed. If it takes the same room as before, nothing
// around it has to be arranged again.
void Tree::check_text(Node &node) {
    if (node.type_ == Type::entry) {
        node.part<EditPart>().stale = true;
    } else if (node.type_ != Type::icon) {
        if (!uses_text(node)) {
            return;
        }
        if (node.part_ != nullptr && node.part<TextPart>().measured && !YGNodeIsDirty(node.yoga_)) {
            auto &text = node.part<TextPart>();
            const bool simple = text.one_line && !text.shortened;
            const float width = text.width;
            const float height = text.height;
            const float baseline = text.baseline;
            damage(node);
            remember(text, make_layout(node, text.limit), text.limit);
            mark(node, flag::moved, flag::moved_inside);
            const auto same = [](float a, float b) {
                return std::ceil(a - 1.F / 64) == std::ceil(b - 1.F / 64);
            };
            if (simple && text.one_line && !text.shortened && same(width, text.width) &&
                same(height, text.height) && baseline == text.baseline) {
                return;
            }
            YGNodeMarkDirty(node.yoga_);
            return;
        }
        if (node.part_ != nullptr) {
            node.part<TextPart>().measured = false;
            node.part<TextPart>().layout.reset();
        }
    }
    damage(node);
    YGNodeMarkDirty(node.yoga_);
}

// --- Styles ---

// Lines have the same width everywhere: whole pixels, and never none.
float Tree::border(float width) const noexcept {
    const float pixels = width * scale_;
    return pixels <= 0 ? 0 : std::fmax(std::floor(pixels + 1.F / 64), 1.F);
}

paint::Edges Tree::borders(const Node &node) const noexcept {
    const paint::Edges edges = node.get(Prop::border_width).edges();
    return {border(edges.top), border(edges.right), border(edges.bottom), border(edges.left)};
}

void Tree::push_style(Node &node) {
    // The value that counts for each property that has one, found in one pass.
    std::array<const Value *, prop_count> own{};
    const unsigned states = node.states_ | 1U << running;
    node.each_value([&](const Value &value) {
        const Value *&best = own[static_cast<std::size_t>(value.prop_)];
        if ((states >> value.state_ & 1U) != 0 &&
            (best == nullptr || value.state_ >= best->state_)) {
            best = &value;
        }
    });
    const auto get = [&](Prop prop) -> const Value & {
        if (const Value *value = own[static_cast<std::size_t>(prop)]) {
            return *value;
        }
        if (node.parent_ == nullptr && surface_) {
            if (const Value &value = initial_value(*surface_, prop)) {
                return value;
            }
        }
        return initial_value(node.type_, prop);
    };
    // For one side or direction, unless the value for all of them is nearer.
    const auto part = [&](Prop one, Prop all) -> const Value & {
        const Value &value = get(one);
        return value && node.nearness(one) >= node.nearness(all) ? value : get(all);
    };
    const YGNodeRef yoga = node.yoga_;
    const float scale = scale_;

    const auto size = [&](Prop prop, auto points, auto percent, auto automatic) {
        const Value &value = get(prop);
        if (value.kind() == Kind::percent) {
            percent(yoga, value.number());
        } else if (value.kind() == Kind::number) {
            points(yoga, value.number() * scale);
        } else {
            automatic(yoga);
        }
    };
    const auto none = [](auto points) { return [points](YGNodeRef to) { points(to, undefined); }; };
    size(Prop::width, YGNodeStyleSetWidth, YGNodeStyleSetWidthPercent, YGNodeStyleSetWidthAuto);
    size(Prop::height, YGNodeStyleSetHeight, YGNodeStyleSetHeightPercent, YGNodeStyleSetHeightAuto);
    size(Prop::min_width, YGNodeStyleSetMinWidth, YGNodeStyleSetMinWidthPercent,
         none(YGNodeStyleSetMinWidth));
    size(Prop::min_height, YGNodeStyleSetMinHeight, YGNodeStyleSetMinHeightPercent,
         none(YGNodeStyleSetMinHeight));
    size(Prop::max_width, YGNodeStyleSetMaxWidth, YGNodeStyleSetMaxWidthPercent,
         none(YGNodeStyleSetMaxWidth));
    size(Prop::max_height, YGNodeStyleSetMaxHeight, YGNodeStyleSetMaxHeightPercent,
         none(YGNodeStyleSetMaxHeight));
    size(Prop::basis, YGNodeStyleSetFlexBasis, YGNodeStyleSetFlexBasisPercent,
         YGNodeStyleSetFlexBasisAuto);
    const Value &ratio = get(Prop::aspect_ratio);
    YGNodeStyleSetAspectRatio(yoga, ratio ? ratio.number() : undefined);

    constexpr Prop margins[] = {Prop::margin_top, Prop::margin_right, Prop::margin_bottom,
                                Prop::margin_left};
    constexpr Prop paddings[] = {Prop::padding_top, Prop::padding_right, Prop::padding_bottom,
                                 Prop::padding_left};
    constexpr Prop insets[] = {Prop::top, Prop::right, Prop::bottom, Prop::left};
    const paint::Edges line = get(Prop::border_width).edges();
    for (std::size_t i = 0; i < sides.size(); ++i) {
        const auto [edge, member] = sides[i];
        const Value &margin = part(margins[i], Prop::margin);
        if (margin.kind() == Kind::automatic) {
            YGNodeStyleSetMarginAuto(yoga, edge);
        } else if (margin.kind() == Kind::percent) {
            YGNodeStyleSetMarginPercent(yoga, edge, margin.number());
        } else {
            YGNodeStyleSetMargin(yoga, edge, margin.edges().*member * scale);
        }
        const Value &padding = part(paddings[i], Prop::padding);
        if (padding.kind() == Kind::percent) {
            YGNodeStyleSetPaddingPercent(yoga, edge, padding.number());
        } else {
            YGNodeStyleSetPadding(yoga, edge, padding.edges().*member * scale);
        }
        const Value &inset = get(insets[i]);
        if (inset.kind() == Kind::percent) {
            YGNodeStyleSetPositionPercent(yoga, edge, inset.number());
        } else {
            YGNodeStyleSetPosition(yoga, edge, inset ? inset.number() * scale : undefined);
        }
        YGNodeStyleSetBorder(yoga, edge, border(line.*member));
    }

    const bool in_scroll = node.parent_ != nullptr && node.parent_->type_ == Type::scroll;
    YGNodeStyleSetFlexGrow(yoga, get(Prop::grow).number());
    const Value &basis = get(Prop::basis);
    const bool only_share = basis.kind() == Kind::number && basis.number() == 0;
    const bool shrink_given = own[static_cast<std::size_t>(Prop::shrink)] != nullptr;
    float shrink = get(Prop::shrink).number();
    if (in_scroll && !shrink_given) {
        // Content that scrolls is as large as it wants to be.
        shrink = 0;
    } else if (only_share &&
               (node.type_ == Type::list || (node.type_ == Type::image && !shrink_given))) {
        // With 0, it would be at least as large as all rows or the whole photo.
        shrink = 1;
    }
    YGNodeStyleSetFlexShrink(yoga, shrink);
    // These have a size of their own, which nothing around them changes.
    const bool stays =
        (node.type_ == Type::icon || node.type_ == Type::ring || node.type_ == Type::switch_) &&
        node.parent_ != nullptr && node.parent_->get(Prop::align).choice<Align>() == Align::stretch;
    const Value &self = get(Prop::align_self);
    YGNodeStyleSetAlignSelf(yoga, self ? align_of(self) : stays ? YGAlignFlexStart : YGAlignAuto);
    YGNodeStyleSetPositionType(yoga, get(Prop::position).choice<Position>() == Position::absolute
                                         ? YGPositionTypeAbsolute
                                         : YGPositionTypeRelative);
    if (!holds_children(node.type_)) {
        return;
    }
    YGNodeStyleSetFlexDirection(yoga, is_row(node) ? YGFlexDirectionRow : YGFlexDirectionColumn);
    // At the root, it is for the text of a tooltip.
    const bool lines = node.parent_ != nullptr && wraps(get(Prop::wrap));
    YGNodeStyleSetFlexWrap(yoga, lines ? YGWrapWrap : YGWrapNoWrap);
    YGNodeStyleSetAlignItems(yoga, align_of(get(Prop::align)));
    YGNodeStyleSetJustifyContent(yoga, justify_of(get(Prop::justify)));
    YGNodeStyleSetOverflow(yoga, node.type_ == Type::scroll ? YGOverflowScroll
                                 : get(Prop::overflow).choice<Overflow>() == Overflow::hidden
                                     ? YGOverflowHidden
                                     : YGOverflowVisible);
    const Value &row_gap = part(Prop::row_gap, Prop::gap);
    const Value &column_gap = part(Prop::column_gap, Prop::gap);
    YGNodeStyleSetGap(yoga, YGGutterRow, row_gap.number() * scale);
    YGNodeStyleSetGap(yoga, YGGutterColumn, column_gap.number() * scale);
    if (node.has(flag::stacked) && !node.part<StackPart>().busy) {
        YGNodeMarkDirty(yoga);
    }
}

// --- From elements to Yoga nodes ---

void Tree::sync_children(Node &node) {
    if (!holds_children(node.type_)) {
        return;
    }
    std::vector<YGNodeRef> list;
    int in_flow = 0;
    for (const NodePtr &child : node.children_) {
        if (!child->has(flag::leaving | flag::hiding) && !child->get(Prop::visible).boolean()) {
            if (child->yoga_ != nullptr) {
                end_input(*child);
                forget_layout(*child);
            }
            continue;
        }
        if (child->yoga_ == nullptr) {
            child->yoga_ = YGNodeNewWithConfig(context_.yoga_config_);
            YGNodeSetContext(child->yoga_, child.get());
            child->flags_ |= flag::to_sync;
        }
        in_flow += child->get(Prop::position).choice<Position>() == Position::relative ? 1 : 0;
        list.push_back(child->yoga_);
    }

    const YGNodeRef yoga = node.yoga_;
    if (node.has(flag::stacked)) {
        node.part_.reset();
        node.flags_ &= ~flag::stacked;
        YGNodeSetMeasureFunc(yoga, nullptr);
    }
    const bool stack = node.type_ == Type::box && in_flow > 1;
    if (list.empty() || stack) {
        YGNodeRemoveAllChildren(yoga);
        if (stack || node.type_ == Type::button) {
            YGNodeSetMeasureFunc(yoga, Yoga::measure);
        }
        YGNodeSetBaselineFunc(yoga, node.type_ == Type::button ? Yoga::baseline : nullptr);
    } else {
        if (node.type_ == Type::button && YGNodeHasMeasureFunc(yoga)) {
            damage(node); // its own text is gone
            YGNodeSetMeasureFunc(yoga, nullptr);
            YGNodeSetBaselineFunc(yoga, nullptr);
            node.part_.reset();
        }
        YGNodeSetChildren(yoga, list.data(), list.size());
        return;
    }
    if (!stack) {
        if (node.type_ == Type::button) {
            YGNodeMarkDirty(yoga);
            damage(node);
        }
        return;
    }
    node.part_ = std::make_unique<StackPart>();
    node.flags_ |= flag::stacked;
    auto &part = node.part<StackPart>();
    part.busy = true;
    for (const YGNodeRef child : list) {
        const YGNodeRef holder = YGNodeNewWithConfig(context_.yoga_config_);
        part.holders.push_back(holder);
        YGNodeSetContext(holder, &node);
        YGNodeStyleSetFlexDirection(holder, YGFlexDirectionColumn);
        YGNodeSetDirtiedFunc(holder, Yoga::dirtied);
        YGNodeInsertChild(holder, child, 0);
    }
    part.busy = false;
    YGNodeMarkDirty(yoga);
}

void Tree::sync(Node &node) {
    const std::uint32_t flags = node.flags_;
    node.flags_ &= ~flag::to_sync;
    if (!holds_children(node.type_) && !YGNodeHasMeasureFunc(node.yoga_)) {
        YGNodeSetMeasureFunc(node.yoga_, Yoga::measure);
        if (node.type_ == Type::text || node.type_ == Type::entry) {
            YGNodeSetBaselineFunc(node.yoga_, Yoga::baseline);
        }
    }
    if (shown_ && (flags & flag::entered) == 0) {
        start_enter(node);
    }
    if ((flags & flag::children) != 0) {
        sync_children(node);
    }
    if ((flags & flag::style) != 0) {
        push_style(node);
        if (YGNodeHasMeasureFunc(node.yoga_)) {
            // Yoga does not know every property that counts for the size.
            YGNodeMarkDirty(node.yoga_);
        }
    }
    if ((flags & flag::text) != 0) {
        check_text(node);
    }
    if (node.type_ == Type::list) {
        sync_rows(node);
        return;
    }
    for (const NodePtr &child : node.children_) {
        if (child->yoga_ != nullptr && child->has(flag::to_sync)) {
            sync(*child);
        }
    }
}

// --- Layout ---

void Tree::calculate() {
    const YGNodeRef yoga = root_->yoga_;
    const auto inside = [](int length, float a, float b) {
        return std::fmax(static_cast<float>(length) - a - b, 0.F);
    };
    YGNodeStyleSetWidth(yoga, inside(width_, around_.left, around_.right));
    YGNodeStyleSetHeight(yoga, inside(height_, around_.top, around_.bottom));
    YGNodeStyleSetMinWidth(yoga, undefined);
    YGNodeStyleSetMinHeight(yoga, undefined);
    YGNodeStyleSetMaxWidth(yoga, undefined);
    YGNodeStyleSetMaxHeight(yoga, undefined);
    if (YGNodeIsDirty(yoga)) {
        YGNodeCalculateLayout(yoga, undefined, undefined, YGDirectionLTR);
    }
}

// Finds out where size transitions to "automatic" end.
void Tree::measure_ends() {
    if (std::ranges::none_of(animations_, &Animation::find_end)) {
        return;
    }
    for (Animation &animation : animations_) {
        if (animation.find_end) {
            animation.node->discard(animation.prop, running);
            if (animation.node->yoga_ != nullptr) {
                push_style(*animation.node);
            }
        }
    }
    calculate();
    for (Animation &animation : animations_) {
        if (!animation.find_end) {
            continue;
        }
        animation.find_end = false;
        Node &node = *animation.node;
        if (node.yoga_ != nullptr) {
            const float size = animation.prop == Prop::width ? YGNodeLayoutGetWidth(node.yoga_)
                                                             : YGNodeLayoutGetHeight(node.yoga_);
            animation.to = Value::number(finite(size) / scale_);
            node.store(animation.prop, running, animation.from);
            push_style(node);
        }
    }
}

void Tree::arrange() {
    if (root_->yoga_ == nullptr) {
        root_->yoga_ = YGNodeNewWithConfig(context_.yoga_config_);
        YGNodeSetContext(root_->yoga_, root_.get());
        root_->flags_ |= flag::to_sync;
    }
    if (root_->has(flag::to_sync)) {
        sync(*root_);
    }
    measure_ends();
    calculate();
    placed_around_ = around_;
    if (YGNodeGetHasNewLayout(root_->yoga_) || resized_ ||
        root_->has(flag::moved | flag::moved_inside)) {
        place(*root_, static_cast<double>(around_.left), static_cast<double>(around_.top),
              {0, 0, width_, height_}, resized_, false);
    }
    resized_ = false;
}

paint::Point Tree::content_size(float max_width, float max_height) {
    refresh_fallback(); // which can have another size
    const paint::Point limit{std::isfinite(max_width) ? std::fmax(max_width, 0.F) : 0,
                             std::isfinite(max_height) ? std::fmax(max_height, 0.F) : 0};
    if (content_known_ && limit.x == content_limit_.x && limit.y == content_limit_.y) {
        return content_size_;
    }
    if (root_->yoga_ == nullptr) {
        root_->yoga_ = YGNodeNewWithConfig(context_.yoga_config_);
        YGNodeSetContext(root_->yoga_, root_.get());
        root_->flags_ |= flag::to_sync;
    }
    sync(*root_);
    const YGNodeRef yoga = root_->yoga_;
    // What the root says about its own size, in real pixels.
    const auto wanted = [&](Prop prop, float room) {
        const Value &value = root_->get(prop);
        return value.kind() == Kind::number                ? value.number() * scale_
               : value.kind() == Kind::percent && room > 0 ? value.number() / 100 * room * scale_
                                                           : undefined;
    };
    const auto most = [&](Prop prop, float room) {
        return std::fmin(wanted(prop, room), room > 0 ? room * scale_ : undefined);
    };
    YGNodeStyleSetWidth(yoga, wanted(Prop::width, limit.x));
    YGNodeStyleSetHeight(yoga, wanted(Prop::height, limit.y));
    YGNodeStyleSetMinWidth(yoga, wanted(Prop::min_width, limit.x));
    YGNodeStyleSetMinHeight(yoga, wanted(Prop::min_height, limit.y));
    YGNodeStyleSetMaxWidth(yoga, most(Prop::max_width, limit.x));
    YGNodeStyleSetMaxHeight(yoga, most(Prop::max_height, limit.y));
    YGNodeCalculateLayout(yoga, undefined, undefined, YGDirectionLTR);
    content_limit_ = limit;
    // Rounded up to whole logical pixels, which is what windows are made of.
    content_size_ = {std::ceil(finite(YGNodeLayoutGetWidth(yoga)) / scale_ - 1.F / 64),
                     std::ceil(finite(YGNodeLayoutGetHeight(yoga)) / scale_ - 1.F / 64)};
    content_known_ = true;
    resized_ = true;
    return content_size_;
}

// --- Places on screen ---

// The room for the text inside of a node. It comes from the box in whole pixels,
// and not from the layout: whatever has the same box as before also has to look the
// same. Its right and bottom can be up to half a pixel outside of the box, so that
// a text has as much room as when it was measured.
paint::Rect Tree::text_box(const Node &node) const noexcept {
    const auto extra = [&](YGEdge edge) {
        return finite(YGNodeLayoutGetPadding(node.yoga_, edge) +
                      YGNodeLayoutGetBorder(node.yoga_, edge));
    };
    const float left = extra(YGEdgeLeft);
    const float top = extra(YGEdgeTop);
    const paint::Rect box = to_rect(node.box_);
    return {box.x + static_cast<float>(to_pixel(left)), box.y + static_cast<float>(to_pixel(top)),
            std::fmax(box.width - left - extra(YGEdgeRight), 0.F),
            std::fmax(box.height - top - extra(YGEdgeBottom), 0.F)};
}

// The room for everything else, which never reaches out of the box.
paint::Rect Tree::content_box(const Node &node) const noexcept {
    const paint::Rect box = to_rect(node.box_);
    paint::Rect inside = text_box(node);
    inside.width = std::clamp(box.x + box.width - inside.x, 0.F, inside.width);
    inside.height = std::clamp(box.y + box.height - inside.y, 0.F, inside.height);
    return inside;
}

void Tree::arrange_stack(Node &node) {
    auto &stack = node.part<StackPart>();
    stack.busy = true;
    for (const YGNodeRef holder : stack.holders) {
        Yoga::pad(node, holder);
        YGNodeStyleSetWidth(holder, finite(YGNodeLayoutGetWidth(node.yoga_)));
        YGNodeStyleSetHeight(holder, finite(YGNodeLayoutGetHeight(node.yoga_)));
        YGNodeStyleSetMaxWidth(holder, undefined);
        YGNodeStyleSetMaxHeight(holder, undefined);
        if (YGNodeIsDirty(holder)) {
            YGNodeCalculateLayout(holder, undefined, undefined, YGDirectionLTR);
        }
    }
    stack.busy = false;
}

// Turns the positions that Yoga worked out, which are relative to the parent,
// into real pixels, and notes what has to be drawn again. Skips everything that
// cannot have changed. Covered means that the area is going to be drawn anyway.
void Tree::place(Node &node, double x, double y, const paint::Area &clip, bool moved,
                 bool covered) {
    const YGNodeRef yoga = node.yoga_;
    if (yoga == nullptr) {
        return;
    }
    const bool fresh = YGNodeGetHasNewLayout(yoga);
    YGNodeSetHasNewLayout(yoga, false);
    moved |= fresh || node.has(flag::moved);
    if (!moved && !node.has(flag::moved_inside)) {
        return;
    }
    x += static_cast<double>(finite(YGNodeLayoutGetLeft(yoga)) +
                             node.get(Prop::translate_x).number() * scale_);
    y += static_cast<double>(finite(YGNodeLayoutGetTop(yoga)) +
                             node.get(Prop::translate_y).number() * scale_);
    if (moved) {
        const int left = to_pixel(x);
        const int top = to_pixel(y);
        const double width = static_cast<double>(finite(YGNodeLayoutGetWidth(yoga)));
        const double height = static_cast<double>(finite(YGNodeLayoutGetHeight(yoga)));
        const paint::Area box{left, top, to_pixel(x + width) - left, to_pixel(y + height) - top};
        const bool changed = !node.has(flag::placed) || !(box == node.box_);
        // The box can stay while the room inside changes.
        const bool other_room = fresh && !changed && has_percent_padding(node);
        if (changed || other_room) {
            if (node.has(flag::placed) && !covered) {
                add_damage(intersection(drawn_area(node), clip));
            }
            node.box_ = box;
            node.flags_ |= flag::placed;
            hover_stale_ = true;
        }
        // Letters far outside of what can be seen can wait until they are near.
        const int near = box.height + static_cast<int>(64 * scale_);
        const bool can_wait = empty(intersection(
            clip, {box.x - near, box.y - near, box.width + 2 * near, box.height + 2 * near}));
        const bool other_ink = ink_stale(node) && !can_wait;
        if (can_wait && uses_text(node) && node.part_ != nullptr) {
            node.part<TextPart>().drop_layout(node.text());
        }
        if (other_ink) {
            find_ink(node);
        }
        if ((changed || other_room || other_ink) && !covered) {
            add_damage(intersection(drawn_area(node), clip));
        }
    }
    if (node.has(flag::stacked) && fresh) {
        arrange_stack(node);
    }
    place_children(node, x, y, clip, moved, covered);
    node.flags_ &= ~(flag::moved | flag::moved_inside);
}

void Tree::place_children(Node &node, double x, double y, const paint::Area &clip, bool moved,
                          bool covered) {
    if (node.type_ == Type::list) {
        arrange_rows(node, y + static_cast<double>(content_box(node).y) - node.box_.y, clip);
    }
    // A scroll area without children may still have a scrollbar, or just have lost it.
    if (node.children_.empty() && !is_scroller(node.type_)) {
        return;
    }
    paint::Area inner = clip;
    if (is_scroller(node.type_) ||
        node.get(Prop::overflow).choice<Overflow>() == Overflow::hidden) {
        inner = intersection(clip, node.box_);
    }
    if (is_scroller(node.type_)) {
        auto &scroll = node.part<ScrollPart>();
        if (node.type_ == Type::scroll) {
            limit_scroll(node, content_length(node));
        }
        const bool sideways = node.get(Prop::horizontal).boolean();
        // Whole pixels, so text stays sharp while it moves.
        const double offset = round_pixel(scroll.position * static_cast<double>(scale_));
        (sideways ? x : y) -= offset;
        // Moving everything inside draws the whole area again.
        if (node.has(flag::moved) && !covered) {
            add_damage(inner);
            covered = true;
        }
    }
    if (node.type_ == Type::list) {
        const auto &list = node.part<ListPart>();
        const paint::Rect content = content_box(node);
        const double left = static_cast<double>(content.x);
        const double top = y + static_cast<double>(content.y) - node.box_.y;
        for (std::size_t i = 0; i < node.children_.size(); ++i) {
            place(*node.children_[i], left, top + list.rows[i].top * static_cast<double>(scale_),
                  inner, moved, covered);
        }
        return;
    }
    for (const NodePtr &child : node.children_) {
        place(*child, x, y, inner, moved, covered);
    }
}

} // namespace minnow::ui
