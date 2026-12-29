#include "text/unicode.hpp"
#include "ui/parts.hpp"
#include "ui/tree.hpp"

#include <charconv>
#include <cmath>
#include <string>

namespace minnow::ui {
namespace {

void append_number(std::string &out, double value) {
    if (!std::isfinite(value)) {
        out += '0';
        return;
    }
    // Fractions come from the scale. Two digits are enough to tell pixels apart.
    char digits[32];
    const auto result =
        std::to_chars(digits, digits + sizeof(digits), std::round(value * 100) / 100);
    out.append(digits, result.ptr);
}

void append_string(std::string &out, std::string_view text) {
    out += '"';
    for (std::size_t at = 0; at < text.size();) {
        const text::Decoded decoded = text::decode(text, at);
        const char32_t character = decoded.character;
        if (character == '"' || character == '\\') {
            out += '\\';
            out += static_cast<char>(character);
        } else if (character == '\n') {
            out += "\\n";
        } else if (character < 0x20) {
            constexpr std::string_view hex = "0123456789abcdef";
            out += "\\u00";
            out += hex[character >> 4U];
            out += hex[character & 0xfU];
        } else if (character == 0xfffd) {
            out += "\ufffd";
        } else {
            out += text.substr(at, decoded.length);
        }
        at += decoded.length;
    }
    out += '"';
}

} // namespace

std::string Tree::dump() const {
    std::string out;
    const auto field = [&](std::string_view name) {
        out += ",\"";
        out += name;
        out += "\":";
    };
    const auto word = [&](std::string_view name, std::string_view text) {
        if (!text.empty()) {
            field(name);
            append_string(out, text);
        }
    };
    const auto number = [&](std::string_view name, double value) {
        field(name);
        append_number(out, value);
    };
    const auto write = [&](const auto &self, const Node &node) -> void {
        out += "{\"type\":\"";
        out += name(node.type_);
        out += '"';
        word("id", node.get(Prop::id).text());
        if (node.has(flag::placed)) {
            const paint::Rect box = node.box();
            number("x", box.x);
            number("y", box.y);
            number("width", box.width);
            number("height", box.height);
        } else {
            field("visible");
            out += "false";
        }
        const Role role = node.get(Prop::role).choice<Role>();
        if (role != Role::none) {
            word("role", choice_name(Choices::Role, static_cast<unsigned>(role)));
        }
        word("label", node.get(Prop::label).text());
        word("text", node.text());
        word("name", node.get(Prop::name).text());
        word("source", node.get(Prop::source).text());
        word("tooltip", node.get(Prop::tooltip).text());
        switch (node.type_) {
        case Type::slider:
        case Type::progress:
        case Type::ring:
            number("value", node.target(Prop::value).number());
            number("min", node.get(Prop::min).number());
            number("max", node.get(Prop::max).number());
            break;
        case Type::switch_:
            field("checked");
            out += node.target(Prop::checked).boolean() ? "true" : "false";
            break;
        case Type::list:
            number("count", node.get(Prop::count).number());
            number("first_row", static_cast<double>(node.part<ListPart>().first));
            [[fallthrough]];
        case Type::scroll:
            number("scroll", node.part<ScrollPart>().position);
            number("scroll_limit", node.part<ScrollPart>().limit());
            break;
        default:
            break;
        }
        for (const auto &[state, text] : {std::pair{State::fallback, "fallback"},
                                          {State::hover, "hover"},
                                          {State::pressed, "pressed"},
                                          {State::disabled, "disabled"}}) {
            if (node.has_state(state)) {
                field(text);
                out += "true";
            }
        }
        if (focused() == &node) {
            field("focused");
            out += "true";
        }
        bool first = true;
        for (const NodePtr &child : node.children_) {
            if (child->gone()) {
                continue;
            }
            if (first) {
                field("children");
                out += '[';
            } else {
                out += ',';
            }
            first = false;
            self(self, *child);
        }
        if (!first) {
            out += ']';
        }
        out += '}';
    };
    write(write, *root_);
    return out;
}

} // namespace minnow::ui
