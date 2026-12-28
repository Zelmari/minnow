#include "shell/overlap.hpp"

#include "base/utf8.hpp"

#include <algorithm>
#include <string_view>
#include <vector>

namespace minnow::shell {
namespace {

using ui::Node;
using ui::Prop;
using ui::Type;

// Something that can be seen, and the part of it that is not cut off.
struct Shape {
    const Node *node;
    paint::Rect area;
};

paint::Rect common(const paint::Rect &a, const paint::Rect &b) {
    const float left = std::max(a.x, b.x);
    const float top = std::max(a.y, b.y);
    return {left, top, std::max(std::min(a.x + a.width, b.x + b.width) - left, 0.F),
            std::max(std::min(a.y + a.height, b.y + b.height) - top, 0.F)};
}

// Rounding can move an edge by a pixel.
bool counts(const paint::Rect &area) {
    return area.width > 1 && area.height > 1;
}

bool moved_on_purpose(const Node &node) {
    const auto negative = [&](Prop prop) {
        const auto &value = node.get(prop);
        if (value.kind() == ui::Value::Kind::percent) {
            return value.number() < 0;
        }
        const auto edges = value.edges();
        return std::min({edges.top, edges.right, edges.bottom, edges.left}) < 0;
    };
    const auto set = [&](Prop prop) { return static_cast<bool>(node.get(prop)); };
    return node.get(Prop::position).choice<ui::Position>() == ui::Position::absolute ||
           set(Prop::top) || set(Prop::right) || set(Prop::bottom) || set(Prop::left) ||
           node.get(Prop::translate_x).number() != 0 || node.get(Prop::translate_y).number() != 0 ||
           negative(Prop::margin) || negative(Prop::margin_top) || negative(Prop::margin_right) ||
           negative(Prop::margin_bottom) || negative(Prop::margin_left);
}

bool ignored(const Node &node) {
    return !node.shown() || node.get(Prop::opacity).number() == 0 || moved_on_purpose(node);
}

bool can_be_seen(const Node &node) {
    switch (node.type()) {
    case Type::text:
    case Type::button:
        return !node.get(Prop::text).text().empty();
    case Type::icon:
        return !node.get(Prop::name).text().empty();
    case Type::image:
        return !node.get(Prop::source).text().empty();
    case Type::row:
    case Type::column:
    case Type::box:
    case Type::scroll:
    case Type::list:
    case Type::spacer:
        return false;
    default:
        return true;
    }
}

void collect(const Node &node, paint::Rect clip, std::vector<Shape> &shapes) {
    if (ignored(node)) {
        return;
    }
    if (node.child_count() == 0) {
        if (const auto area = common(node.box(), clip); can_be_seen(node) && counts(area)) {
            shapes.push_back({&node, area});
        }
        return;
    }
    if (node.type() == Type::scroll || node.type() == Type::list ||
        node.get(Prop::overflow).choice<ui::Overflow>() == ui::Overflow::hidden) {
        clip = common(clip, node.box());
    }
    for (std::size_t i = 0; i < node.child_count(); ++i) {
        collect(*node.child(i), clip, shapes);
    }
}

std::string name(const Node &node) {
    std::string result = "the " + std::string(ui::name(node.type()));
    if (const auto id = node.get(Prop::id).text(); !id.empty()) {
        return result + " with the id '" + std::string(id) + "'";
    }
    std::string_view text;
    if (node.type() == Type::text || node.type() == Type::button) {
        text = node.get(Prop::text).text();
    } else if (node.type() == Type::icon) {
        text = node.get(Prop::name).text();
    } else if (node.type() == Type::image) {
        text = node.get(Prop::source).text();
    }
    if (text.empty()) {
        return result;
    }
    constexpr std::size_t most = 40;
    return result + " '" + clean_line(text, most) + (text.size() > most ? "…'" : "'");
}

} // namespace

std::optional<std::string> find_overlap(const Node &root) {
    if (ignored(root)) {
        return std::nullopt;
    }
    constexpr paint::Rect everywhere{-1e9F, -1e9F, 2e9F, 2e9F};
    // Elements in a box are meant to lie on top of each other.
    if (root.type() != Type::box) {
        std::vector<std::vector<Shape>> parts(root.child_count());
        for (std::size_t i = 0; i < parts.size(); ++i) {
            collect(*root.child(i), everywhere, parts[i]);
        }
        for (std::size_t i = 0; i < parts.size(); ++i) {
            const auto room = root.child(i)->box();
            for (const auto &shape : parts[i]) {
                const auto inside = common(shape.area, room);
                if (shape.area.width - inside.width <= 1 &&
                    shape.area.height - inside.height <= 1) {
                    continue;
                }
                for (std::size_t j = 0; j < parts.size(); ++j) {
                    const auto other = std::ranges::find_if(parts[j], [&](const Shape &next) {
                        return counts(common(shape.area, next.area));
                    });
                    if (j != i && other != parts[j].end()) {
                        return name(*shape.node) + " and " + name(*other->node);
                    }
                }
            }
        }
    }
    for (std::size_t i = 0; i < root.child_count(); ++i) {
        if (auto found = find_overlap(*root.child(i))) {
            return found;
        }
    }
    return std::nullopt;
}

} // namespace minnow::shell
