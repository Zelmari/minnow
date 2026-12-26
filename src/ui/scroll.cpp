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
// nothing to scroll.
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
    const float length =
        std::fmin(std::fmax(track * static_cast<float>(scroll.viewport / scroll.content),
                            node.get(Prop::scrollbar_min_length).number() * scale_),
                  track);
    const float at =
        std::round(inset + (track - length) * static_cast<float>(scroll.position / scroll.limit()));
    if (sideways) {
        return {box.x + at, box.y + box.height - inset - width, std::round(length), width};
    }
    return {box.x + box.width - inset - width, box.y + at, width, std::round(length)};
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

// Makes the rows that can be seen, and frees the ones that are far away.
//
// If their heights differ, the ones above are not known. Their place is worked
// out from the average, and corrected without moving what is on screen.
void Tree::arrange_rows(Node &node) {
    auto &list = node.part<ListPart>();
    const auto count = static_cast<std::size_t>(node.get(Prop::count).number());
    const bool varies = node.get(Prop::row_height_varies).boolean();
    const float gap = node.get(Prop::gap).number();
    const double fixed = static_cast<double>(node.get(Prop::row_height).number()) + gap;
    const float width = content_box(node).width;
    const double view = content_box(node).height / static_cast<double>(scale_);
    const double padding = (YGNodeLayoutGetPadding(node.yoga_, YGEdgeTop) +
                            YGNodeLayoutGetPadding(node.yoga_, YGEdgeBottom)) /
                           static_cast<double>(scale_);
    auto &rows = list.rows;
    auto &nodes = node.children_;

    const auto pitch = [&] { return varies && list.seen != 0 ? list.average : fixed; };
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
        return std::isfinite(height) ? std::fmax(height, 1.0) : fixed - gap;
    };
    const auto create = [&](std::size_t index) {
        NodePtr row = make_row(node, index);
        const double height = measure(*row);
        ++list.seen;
        list.average += (height + gap - list.average) / static_cast<double>(list.seen);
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
    }

    double view_top = list.position;
    if (list.wanted >= 0 && count != 0) {
        const auto wanted = std::min(static_cast<std::size_t>(list.wanted), count - 1);
        const bool known = wanted >= list.first && wanted < list.first + rows.size();
        // Counted from the rows that are known, because they are where they are.
        const double top =
            known          ? rows[wanted - list.first].top
            : rows.empty() ? static_cast<double>(wanted) * pitch()
            : wanted < list.first
                ? rows.front().top - static_cast<double>(list.first - wanted) * pitch()
                : rows.back().top + rows.back().height + gap +
                      static_cast<double>(wanted - list.first - rows.size()) * pitch();
        const double bottom = top + (known ? rows[wanted - list.first].height : pitch() - gap);
        // The shortest way that shows all of it.
        if (top < view_top || bottom - top > view) {
            view_top = top;
        } else if (bottom > view_top + view) {
            view_top = bottom - view;
        }
    }
    const auto total = [&] {
        if (rows.empty()) {
            return std::fmax(static_cast<double>(count) * pitch() - gap, 0.0);
        }
        const std::size_t after = count - list.first - rows.size();
        return rows.back().top + rows.back().height + static_cast<double>(after) * pitch();
    };
    view_top = std::clamp(view_top, 0.0, std::fmax(total() - view, 0.0));

    // Too far away from what exists: start again there.
    if (!rows.empty() &&
        (rows.front().top > view_top + view || rows.back().top + rows.back().height < view_top)) {
        drop(0, rows.size());
    }
    if (rows.empty() && count != 0 && view > 0) {
        list.first = std::min(static_cast<std::size_t>(view_top / pitch()), count - 1);
        const double top = static_cast<double>(list.first) * pitch();
        auto [row, height] = create(list.first);
        rows.push_back({top, height});
        nodes.push_back(std::move(row));
    }
    if (!rows.empty()) {
        // Everything below the first row follows from it.
        for (std::size_t i = 1; i < rows.size(); ++i) {
            rows[i].top = rows[i - 1].top + rows[i - 1].height + gap;
        }
        while (rows.front().top > view_top && list.first != 0) {
            auto [row, height] = create(list.first - 1);
            rows.insert(rows.begin(), {rows.front().top - height - gap, height});
            nodes.insert(nodes.begin(), std::move(row));
            --list.first;
        }
        while (list.first + rows.size() < count &&
               rows.back().top + rows.back().height + gap < view_top + view) {
            auto [row, height] = create(list.first + rows.size());
            rows.push_back({rows.back().top + rows.back().height + gap, height});
            nodes.push_back(std::move(row));
        }
        // Now that these heights are known, correct the guess about the rest.
        const double right = static_cast<double>(list.first) * pitch();
        const double shift = right - rows.front().top;
        if (shift != 0) {
            for (ListPart::Row &row : rows) {
                row.top += shift;
            }
            view_top += shift;
            if (list.gliding) {
                list.from += shift;
                list.to += shift;
            }
        }
        std::size_t above = 0;
        while (above < rows.size() && rows[above].top + rows[above].height <= view_top) {
            ++above;
        }
        if (above > spare_rows) {
            drop(0, above - spare_rows);
            list.first += above - spare_rows;
        }
        std::size_t below = 0;
        while (below < rows.size() && rows[rows.size() - 1 - below].top >= view_top + view) {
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
    limit_scroll(node, total() + padding);
    // The row that was asked for may have turned out to be larger than expected.
    if (list.wanted >= 0) {
        const auto wanted = static_cast<std::size_t>(list.wanted);
        list.wanted = -1;
        if (varies && wanted < count) {
            const bool known = wanted >= list.first && wanted < list.first + rows.size();
            const bool seen = known && (rows[wanted - list.first].top >= list.position - 0.5F) &&
                              (rows[wanted - list.first].top + rows[wanted - list.first].height <=
                                   list.position + view + 0.5F ||
                               rows[wanted - list.first].height > view);
            if (!seen && list.tries < 4) {
                ++list.tries;
                list.wanted = static_cast<std::ptrdiff_t>(wanted);
                arrange_rows(node);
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
