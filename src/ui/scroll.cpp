#include "base/limits.hpp"
#include "ui/parts.hpp"
#include "ui/tree.hpp"

#include <algorithm>
#include <cmath>
#include <iterator>
#include <utility>

namespace minnow::ui {
namespace {

// Rows this far out of sight are kept, so small movements reuse them.
constexpr std::size_t spare_rows = 4;

} // namespace

// --- Scroll areas ---

// How much there is inside of a scroll area, in logical pixels.
double Tree::content_length(const Node &node) const noexcept {
    const bool sideways = node.get(Prop::horizontal).boolean();
    const YGEdge finish = sideways ? YGEdgeRight : YGEdgeBottom;
    float content = 0;
    for (const NodePtr &child : node.children_) {
        if (child->yoga_ == nullptr) {
            continue;
        }
        const float at =
            sideways ? YGNodeLayoutGetLeft(child->yoga_) : YGNodeLayoutGetTop(child->yoga_);
        const float size =
            sideways ? YGNodeLayoutGetWidth(child->yoga_) : YGNodeLayoutGetHeight(child->yoga_);
        content = std::fmax(content, at + size + YGNodeLayoutGetMargin(child->yoga_, finish));
    }
    // Both paddings scroll along with the content, the borders do not.
    content += YGNodeLayoutGetPadding(node.yoga_, finish) -
               YGNodeLayoutGetBorder(node.yoga_, sideways ? YGEdgeLeft : YGEdgeTop);
    return std::isfinite(content) ? std::fmax(content, 0.F) / static_cast<double>(scale_) : 0;
}

// Notes how far an area can scroll after its layout.
void Tree::limit_scroll(Node &node, double content) {
    auto &scroll = node.part<ScrollPart>();
    const bool sideways = node.get(Prop::horizontal).boolean();
    const YGNodeRef yoga = node.yoga_;
    const float size = sideways ? YGNodeLayoutGetWidth(yoga) : YGNodeLayoutGetHeight(yoga);
    const float lines =
        sideways
            ? YGNodeLayoutGetBorder(yoga, YGEdgeLeft) + YGNodeLayoutGetBorder(yoga, YGEdgeRight)
            : YGNodeLayoutGetBorder(yoga, YGEdgeTop) + YGNodeLayoutGetBorder(yoga, YGEdgeBottom);
    const double viewport =
        std::isfinite(size - lines) ? (size - lines) / static_cast<double>(scale_) : 0;
    if (content != scroll.content || viewport != scroll.viewport) {
        damage_thumb(node);
        scroll.content = content;
        scroll.viewport = viewport;
        scroll.position = std::clamp(scroll.position, 0.0, scroll.limit());
        damage_thumb(node);
    }
    scroll.position = std::clamp(scroll.position, 0.0, scroll.limit());
}

void Tree::damage_thumb(const Node &node) {
    const paint::Rect thumb = scroll_thumb(node);
    add_damage(intersection({static_cast<int>(thumb.x), static_cast<int>(thumb.y),
                             static_cast<int>(thumb.width), static_cast<int>(thumb.height)},
                            clip_around(node)));
}

// Where the handle of the scrollbar is, in real pixels. Empty if there is
// nothing to scroll or no room for it.
paint::Rect Tree::scroll_thumb(const Node &node) const noexcept {
    const auto &scroll = node.part<ScrollPart>();
    if (scroll.limit() < 0.5F || !node.get(Prop::scrollbar).boolean()) {
        return {};
    }
    const bool sideways = node.get(Prop::horizontal).boolean();
    const paint::Rect box = to_rect(node.box_);
    const float width = std::round(node.get(Prop::scrollbar_width).number() * scale_);
    const float inset = std::round(node.get(Prop::scrollbar_margin).number() * scale_);
    const float track = (sideways ? box.width : box.height) - 2 * inset;
    if (track < width || (sideways ? box.height : box.width) < width + 2 * inset) {
        return {};
    }
    // Whole pixels before anything else, so that it ends where the track does.
    const float length =
        std::round(std::fmin(std::fmax(track * static_cast<float>(scroll.viewport / scroll.content),
                                       node.get(Prop::scrollbar_min_length).number() * scale_),
                             track));
    const float at =
        std::round(inset + (track - length) * static_cast<float>(scroll.position / scroll.limit()));
    if (sideways) {
        return {box.x + at, box.y + box.height - inset - width, length, width};
    }
    return {box.x + box.width - inset - width, box.y + at, width, length};
}

void Tree::set_scroll(Node &node, double position, const Transition &glide) {
    auto &scroll = node.part<ScrollPart>();
    position = std::isfinite(position) ? std::clamp(position, 0.0, scroll.limit()) : 0;
    if (glide.duration > 0 && !context_.reduced_motion_ && shown_) {
        if (position == (scroll.gliding ? scroll.to : scroll.position)) {
            return;
        }
        scroll.from = scroll.position;
        scroll.to = position;
        scroll.duration = glide.duration;
        scroll.delay = glide.delay;
        scroll.easing = glide.easing;
        scroll.started = false;
        scroll.gliding = true;
        if (std::ranges::find(scrolling_, node.handle()) == scrolling_.end()) {
            scrolling_.push_back(node.handle());
        }
        request_frame();
        return;
    }
    scroll.gliding = false;
    if (position != scroll.position) {
        scroll.position = position;
        mark(node, flag::moved, flag::moved_inside);
        hover_stale_ = true;
        request_frame();
    }
}

// Returns whether the area could move that way.
bool Tree::scroll_by(Node &node, paint::Point delta, bool smooth) {
    const bool sideways = node.get(Prop::horizontal).boolean();
    // A normal wheel also moves areas that only scroll sideways.
    const float by = sideways && delta.x != 0 ? delta.x : delta.y;
    return scroll_far(node, by * node.get(Prop::scroll_speed).number(), smooth);
}

bool Tree::scroll_far(Node &node, double by, bool smooth) {
    const auto &scroll = node.part<ScrollPart>();
    const double now = scroll.gliding ? scroll.to : scroll.position;
    if (by == 0 || (by < 0 ? now <= 0 : now >= scroll.limit())) {
        return false;
    }
    set_scroll(
        node, now + by,
        smooth
            ? transition_of(node.get(Prop::scroll_transition), {}, parts()).value_or(Transition{})
            : Transition{});
    return true;
}

// Goes on for as far as the finger was fast.
void Tree::flick(Node &node) {
    const auto &scroll = node.part<ScrollPart>();
    const float distance = scroll.speed * node.get(Prop::flick_distance).number();
    set_scroll(node, scroll.position + distance,
               transition_of(node.get(Prop::flick_transition), {}, parts()).value_or(Transition{}));
}

// Everything inside of a node that goes away jumps to where it was going.
void Tree::end_scrolling(const Node &around) {
    std::erase_if(scrolling_, [&](Handle handle) {
        Node *node = context_.find(handle);
        if (node == nullptr || !is_part_of(node, around)) {
            return node == nullptr;
        }
        auto &scroll = node->part<ScrollPart>();
        if (scroll.gliding) {
            scroll.position = scroll.to;
            scroll.gliding = false;
        }
        return true;
    });
}

void Tree::advance_scrolling(Time now) {
    for (std::size_t i = 0; i < scrolling_.size();) {
        Node *node = context_.find(scrolling_[i]);
        ScrollPart *scroll = node != nullptr ? &node->part<ScrollPart>() : nullptr;
        if (scroll == nullptr || !scroll->gliding || node->yoga_ == nullptr) {
            scrolling_.erase(scrolling_.begin() + static_cast<std::ptrdiff_t>(i));
            continue;
        }
        if (!scroll->started) {
            scroll->started = true;
            scroll->start = now;
        }
        const float t =
            (std::chrono::duration<float>(now - scroll->start).count() - scroll->delay) /
            scroll->duration;
        const bool done = t >= 1 || context_.reduced_motion_;
        const double position =
            done ? scroll->to : scroll->from + (scroll->to - scroll->from) * scroll->easing.at(t);
        if (position != scroll->position) {
            scroll->position = position;
            mark(*node, flag::moved, flag::moved_inside);
            hover_stale_ = true;
        }
        scroll->gliding = !done;
        ++i;
    }
    std::erase_if(scrolling_, [&](Handle handle) {
        const Node *node = context_.find(handle);
        return node == nullptr || !node->part<ScrollPart>().gliding;
    });
}

// --- Lists ---

// Rows are laid out on their own: a change in one never touches the others.
void Tree::sync_rows(Node &list) {
    for (const NodePtr &row : list.children_) {
        if (row->has(flag::to_sync)) {
            sync(*row);
        }
        if (YGNodeIsDirty(row->yoga_)) {
            mark(list, flag::moved_inside, flag::moved_inside);
        }
    }
}

NodePtr Tree::make_row(Node &list, std::size_t index) {
    NodePtr row = context_.create(Type::column);
    row->parent_ = &list;
    row->refresh_enabled();
    if (const Value &callback = list.get(Prop::on_row)) {
        host_.fill_row(list, callback.index(), index, *row);
    }
    row->enter_tree(this);
    // Rows come and go while scrolling, which is not the same as appearing.
    const auto entered = [](const auto &self, Node &element) -> void {
        element.flags_ |= flag::entered;
        for (const NodePtr &child : element.children_) {
            self(self, *child);
        }
    };
    entered(entered, *row);
    row->yoga_ = YGNodeNewWithConfig(context_.yoga_config_);
    YGNodeSetContext(row->yoga_, row.get());
    sync(*row);
    return row;
}

double ListPart::pitch(const Node &node) const noexcept {
    const bool varies = node.get(Prop::row_height_varies).boolean() && seen != 0;
    const double height =
        varies ? average : static_cast<double>(node.get(Prop::row_height).number());
    return std::fmax(height + static_cast<double>(node.get(Prop::gap).number()), 1.0);
}

double ListPart::length(const Node &node) const noexcept {
    const auto count = static_cast<std::size_t>(node.get(Prop::count).number());
    if (rows.empty() || !node.get(Prop::row_height_varies).boolean()) {
        const auto gap = static_cast<double>(node.get(Prop::gap).number());
        return std::fmax(static_cast<double>(count) * pitch(node) - gap, 0.0);
    }
    const std::size_t known = first + rows.size();
    return rows.back().top + rows.back().height +
           static_cast<double>(count > known ? count - known : 0) * pitch(node);
}

// Makes the rows that can be seen, and frees the ones that are far away. The
// list can be inside of other scroll areas, which cut off everything outside of
// the clip. Top is where the first row is if nothing is scrolled in the list.
//
// If their heights differ, the ones above are not known. Their place is worked
// out from the average, and corrected without moving what is on screen.
void Tree::arrange_rows(Node &node, double top, const paint::Area &clip) {
    auto &list = node.part<ListPart>();
    const auto count = static_cast<std::size_t>(node.get(Prop::count).number());
    const bool varies = node.get(Prop::row_height_varies).boolean();
    const auto gap = static_cast<double>(node.get(Prop::gap).number());
    const float width = content_box(node).width;
    const double view = content_box(node).height / static_cast<double>(scale_);
    const double padding = (YGNodeLayoutGetPadding(node.yoga_, YGEdgeTop) +
                            YGNodeLayoutGetPadding(node.yoga_, YGEdgeBottom)) /
                           static_cast<double>(scale_);
    auto &rows = list.rows;
    auto &nodes = node.children_;

    const auto pitch = [&] { return list.pitch(node); };
    const auto total = [&] { return list.length(node); };
    // It is as high as all of its rows, so it cannot scroll by itself.
    const bool whole = view * static_cast<double>(scale_) + 1 >= static_cast<double>(list.natural);
    // The part of the list that can be seen, counted from its top.
    const auto within = [&](double edge) {
        return std::clamp((edge - top) / static_cast<double>(scale_), 0.0, view);
    };
    const double hidden = within(clip.y);
    const double seen = std::fmax(within(clip.y + static_cast<double>(clip.height)) - hidden, 0.0);
    const auto drop = [&](std::size_t begin, std::size_t end) {
        for (std::size_t i = begin; i < end; ++i) {
            damage_everything(*nodes[i]);
        }
        nodes.erase(nodes.begin() + static_cast<std::ptrdiff_t>(begin),
                    nodes.begin() + static_cast<std::ptrdiff_t>(end));
        rows.erase(rows.begin() + static_cast<std::ptrdiff_t>(begin),
                   rows.begin() + static_cast<std::ptrdiff_t>(end));
    };
    // Gives a row its size, and returns its height in logical pixels.
    const auto measure = [&](Node &row) {
        YGNodeStyleSetWidth(row.yoga_, width);
        if (varies) {
            YGNodeStyleSetHeightAuto(row.yoga_);
        } else {
            YGNodeStyleSetHeight(row.yoga_, node.get(Prop::row_height).number() * scale_);
        }
        if (YGNodeIsDirty(row.yoga_)) {
            YGNodeCalculateLayout(row.yoga_, YGUndefined, YGUndefined, YGDirectionLTR);
        }
        const double height = YGNodeLayoutGetHeight(row.yoga_) / static_cast<double>(scale_);
        return std::isfinite(height) ? std::fmax(height, 1.0) : 1.0;
    };
    const auto create = [&](std::size_t index) {
        NodePtr row = make_row(node, index);
        const double height = measure(*row);
        ++list.seen;
        list.average += (height - list.average) / static_cast<double>(list.seen);
        return std::pair(std::move(row), height);
    };

    if (list.refill) {
        list.refill = false;
        drop(0, rows.size());
    }
    if (list.first + rows.size() > count) {
        drop(count > list.first ? count - list.first : 0, rows.size());
    }
    // Rows that changed, or that got another width.
    for (std::size_t i = 0; i < rows.size(); ++i) {
        rows[i].height = measure(*nodes[i]);
        if (i != 0) {
            rows[i].top = rows[i - 1].top + rows[i - 1].height + gap;
        }
    }

    double view_top = whole ? 0 : list.position;
    // Moves all rows, and what is on screen along with them if it can scroll.
    const auto shift = [&](double by) {
        for (ListPart::Row &row : rows) {
            row.top += by;
        }
        if (!whole) {
            view_top += by;
            if (list.gliding) {
                list.from += by;
                list.to += by;
            }
        }
    };
    if (!varies && !rows.empty()) {
        shift(static_cast<double>(list.first) * pitch() - rows.front().top);
    }
    if (list.wanted >= 0 && count != 0) {
        const auto wanted = std::min(static_cast<std::size_t>(list.wanted), count - 1);
        const bool known = wanted >= list.first && wanted < list.first + rows.size();
        // Counted from the rows that are known, because they are where they are.
        const double begin =
            known          ? rows[wanted - list.first].top
            : rows.empty() ? static_cast<double>(wanted) * pitch()
            : wanted < list.first
                ? rows.front().top - static_cast<double>(list.first - wanted) * pitch()
                : rows.back().top + rows.back().height + gap +
                      static_cast<double>(wanted - list.first - rows.size()) * pitch();
        const double bottom = begin + (known ? rows[wanted - list.first].height : pitch() - gap);
        // The shortest way that shows all of it.
        if (begin < view_top || bottom - begin > view) {
            view_top = begin;
        } else if (bottom > view_top + view) {
            view_top = bottom - view;
        }
    }
    view_top = whole ? 0 : std::clamp(view_top, 0.0, std::fmax(total() - view, 0.0));

    // Too far away from what exists: start again there.
    if (!rows.empty() && (rows.front().top > view_top + hidden + seen ||
                          rows.back().top + rows.back().height < view_top + hidden)) {
        drop(0, rows.size());
    }
    if (rows.empty() && count != 0 && view > 0) {
        // Where its end can be seen, the last row is there, whatever the guess.
        const bool from_end = whole && hidden > 0 && hidden + seen >= view;
        list.first =
            from_end ? count - 1
                     : std::min(static_cast<std::size_t>((view_top + hidden) / pitch()), count - 1);
        const double begin = static_cast<double>(list.first) * pitch();
        auto [row, height] = create(list.first);
        rows.push_back({from_end ? view - height : begin, height});
        nodes.push_back(std::move(row));
    }
    if (!rows.empty()) {
        const auto fill_above = [&] {
            while (rows.front().top > view_top + hidden && list.first != 0 &&
                   rows.size() < limits::list_rows) {
                auto [row, height] = create(list.first - 1);
                rows.insert(rows.begin(), {rows.front().top - height - gap, height});
                nodes.insert(nodes.begin(), std::move(row));
                --list.first;
            }
        };
        fill_above();
        if (whole && (list.first == 0 || rows.front().top <= 0)) {
            shift(static_cast<double>(list.first) * pitch() - rows.front().top);
            fill_above();
        }
        while (list.first + rows.size() < count && rows.size() < limits::list_rows &&
               rows.back().top + rows.back().height + gap < view_top + hidden + seen) {
            auto [row, height] = create(list.first + rows.size());
            rows.push_back({rows.back().top + rows.back().height + gap, height});
            nodes.push_back(std::move(row));
        }
        if (!whole) {
            // Now that these heights are known, correct the guess about the rest.
            shift(static_cast<double>(list.first) * pitch() - rows.front().top);
        }
        std::size_t above = 0;
        while (above < rows.size() && rows[above].top + rows[above].height <= view_top + hidden) {
            ++above;
        }
        if (above > spare_rows) {
            drop(0, above - spare_rows);
            list.first += above - spare_rows;
        }
        std::size_t below = 0;
        while (below < rows.size() &&
               rows[rows.size() - 1 - below].top >= view_top + hidden + seen) {
            ++below;
        }
        if (below > spare_rows) {
            drop(rows.size() - (below - spare_rows), rows.size());
        }
    } else {
        list.first = 0;
    }
    const double position = std::clamp(view_top, 0.0, std::fmax(total() - view, 0.0));
    if (position != list.position) {
        list.position = position;
        node.flags_ |= flag::moved;
    }
    limit_scroll(node, (whole ? std::fmin(total(), view) : total()) + padding);
    // The layout did not know how high the rows are.
    const double length = total() * static_cast<double>(scale_);
    const auto natural = static_cast<double>(list.natural);
    if (varies && std::abs(length - natural) >= std::fmax(natural * 1e-6, 1.0) &&
        (whole || length < view * static_cast<double>(scale_)) && std::isfinite(natural)) {
        mark(node, flag::style, flag::inside);
        request_frame();
    }
    // The row that was asked for may have turned out to be larger than expected.
    if (list.wanted >= 0) {
        const auto wanted = static_cast<std::size_t>(list.wanted);
        list.wanted = -1;
        if (varies && wanted < count) {
            const bool known = wanted >= list.first && wanted < list.first + rows.size();
            const bool shown = known && (rows[wanted - list.first].top >= list.position - 0.5F) &&
                               (rows[wanted - list.first].top + rows[wanted - list.first].height <=
                                    list.position + view + 0.5F ||
                                rows[wanted - list.first].height > view);
            if (!shown && list.tries < 4) {
                ++list.tries;
                list.wanted = static_cast<std::ptrdiff_t>(wanted);
                arrange_rows(node, top, clip);
                return;
            }
        }
        list.tries = 0;
    }
}

// --- For the outside ---

double Node::scroll_position() const noexcept {
    if (!is_scroller(type_)) {
        return 0;
    }
    const auto &scroll = part<ScrollPart>();
    return scroll.gliding ? scroll.to : scroll.position;
}

void Node::scroll_to(double position) {
    if (!is_scroller(type_) || !std::isfinite(position)) {
        return;
    }
    if (tree_ != nullptr && has(flag::placed)) {
        tree_->set_scroll(*this, position);
    } else {
        // Limited after the first layout.
        part<ScrollPart>().position = std::fmax(position, 0.0);
    }
}

void Node::scroll_to_row(std::size_t row) {
    if (type_ != Type::list) {
        return;
    }
    auto &list = part<ListPart>();
    list.wanted = static_cast<std::ptrdiff_t>(std::min<std::size_t>(row, 1U << 30U));
    list.gliding = false;
    if (tree_ != nullptr) {
        tree_->mark(*this, flag::moved, flag::moved_inside);
        tree_->request_frame();
    }
}

void Node::refresh_rows() {
    if (type_ != Type::list) {
        return;
    }
    part<ListPart>().refill = true;
    if (tree_ != nullptr) {
        tree_->mark(*this, flag::moved, flag::moved_inside);
        tree_->request_frame();
    }
}

void Node::scroll_into_view() {
    if (tree_ == nullptr || !has(flag::placed)) {
        return;
    }
    for (Node *area = parent_; area != nullptr; area = area->parent_) {
        if (!is_scroller(area->type_) || !area->has(flag::placed)) {
            continue;
        }
        const bool sideways = area->get(Prop::horizontal).boolean();
        const paint::Area &outer = area->box_;
        const int before = sideways ? box_.x - outer.x : box_.y - outer.y;
        const int after = sideways ? box_.x + box_.width - outer.x - outer.width
                                   : box_.y + box_.height - outer.y - outer.height;
        const int by = before < 0 ? before : after > 0 ? std::min(after, before) : 0;
        if (by != 0) {
            const auto &scroll = area->part<ScrollPart>();
            tree_->set_scroll(*area, scroll.position + by / static_cast<double>(tree_->scale_));
        }
    }
}

} // namespace minnow::ui
