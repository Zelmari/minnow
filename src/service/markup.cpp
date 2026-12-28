#include "service/markup.hpp"

#include "base/utf8.hpp"

#include <algorithm>
#include <array>
#include <charconv>
#include <optional>
#include <utility>

namespace minnow {
namespace {

// Names and attributes of markup may take this many times the space of the text.
constexpr std::size_t overhead = 4;
constexpr std::size_t max_tag = MarkedText::max_link + 256;
constexpr std::size_t max_entity = 10;

bool is_space(char c) noexcept {
    return c == ' ' || c == '\n';
}

char lower(char c) noexcept {
    return c >= 'A' && c <= 'Z' ? static_cast<char>(c - 'A' + 'a') : c;
}

bool is_letter(char c) noexcept {
    return lower(c) >= 'a' && lower(c) <= 'z';
}

bool same_word(std::string_view one, std::string_view other) noexcept {
    return std::ranges::equal(one, other, {}, lower, lower);
}

// With all of its bytes. The text is valid UTF-8 and not empty.
std::string_view first_character(std::string_view text) noexcept {
    std::size_t size = 1;
    while (size < text.size() && (static_cast<unsigned char>(text[size]) & 0xc0) == 0x80) {
        ++size;
    }
    return text.substr(0, size);
}

void append_character(std::string &text, std::uint32_t code) {
    if (code < 0x80) {
        text += static_cast<char>(code);
        return;
    }
    const int more = code < 0x800 ? 1 : code < 0x10000 ? 2 : 3;
    constexpr std::array<unsigned, 4> lead = {0, 0xc0, 0xe0, 0xf0};
    text += static_cast<char>(lead.at(static_cast<std::size_t>(more)) | code >> (6 * more));
    for (int i = more - 1; i >= 0; --i) {
        text += static_cast<char>(0x80 | (code >> (6 * i) & 0x3f));
    }
}

// Takes "&amp;" or "&#39;" from the front of the text.
std::optional<std::string> take_entity(std::string_view &text) {
    const auto end = text.substr(0, max_entity + 1).find(';');
    if (end == std::string_view::npos) {
        return std::nullopt;
    }
    auto name = text.substr(1, end - 1);
    std::string result;
    if (name.starts_with('#')) {
        name.remove_prefix(1);
        const bool hex = name.starts_with('x') || name.starts_with('X');
        if (hex) {
            name.remove_prefix(1);
        }
        std::uint32_t code = 0;
        const auto [last, error] =
            std::from_chars(name.data(), name.data() + name.size(), code, hex ? 16 : 10);
        if (error != std::errc() || last != name.data() + name.size()) {
            return std::nullopt;
        }
        if (code == 0 || code > 0x10ffff || (code >= 0xd800 && code < 0xe000)) {
            code = 0xfffd;
        }
        append_character(result, code);
        result = clean_text(result, result.size());
    } else {
        constexpr std::array<std::pair<std::string_view, std::string_view>, 6> names = {
            {{"amp", "&"},
             {"lt", "<"},
             {"gt", ">"},
             {"quot", "\""},
             {"apos", "'"},
             {"nbsp", "\u00a0"}}};
        const auto *const found =
            std::ranges::find(names, name, &std::pair<std::string_view, std::string_view>::first);
        if (found == names.end()) {
            return std::nullopt;
        }
        result = found->second;
    }
    text.remove_prefix(end + 1);
    return result;
}

std::string without_entities(std::string_view text) {
    std::string result;
    while (!text.empty()) {
        if (text.front() == '&') {
            if (const auto character = take_entity(text)) {
                result += *character;
                continue;
            }
        }
        result += text.front();
        text.remove_prefix(1);
    }
    return result;
}

struct Tag {
    enum class Kind : std::uint8_t { bold, italic, underline, link, line_break, image };
    Kind kind;
    bool closing;
    std::string_view attributes;
};

// Takes a tag that we know from the front of the text.
std::optional<Tag> take_tag(std::string_view &text) {
    constexpr std::array<std::pair<std::string_view, Tag::Kind>, 6> names = {
        {{"b", Tag::Kind::bold},
         {"i", Tag::Kind::italic},
         {"u", Tag::Kind::underline},
         {"a", Tag::Kind::link},
         {"br", Tag::Kind::line_break},
         {"img", Tag::Kind::image}}};
    auto rest = text.substr(1, max_tag);
    const bool closing = rest.starts_with('/');
    if (closing) {
        rest.remove_prefix(1);
    }
    const auto length = rest.find_first_of(" \n/>");
    if (length == std::string_view::npos) {
        return std::nullopt;
    }
    const auto *const known = std::ranges::find_if(
        names, [&](const auto &entry) { return same_word(entry.first, rest.substr(0, length)); });
    if (known == names.end()) {
        return std::nullopt;
    }
    rest.remove_prefix(length);
    char quote = 0;
    char before = 0;
    bool assigned = false;
    for (std::size_t i = 0; i < rest.size(); ++i) {
        const char c = rest[i];
        if (quote != 0) {
            quote = c == quote ? '\0' : quote;
        } else if (c == '"' || c == '\'') {
            quote = c;
        } else if (c == '>') {
            const auto attributes = rest.substr(0, i);
            // "a <b and c> d" is no tag.
            if (!assigned && attributes.find_first_not_of(" \n/") != std::string_view::npos) {
                return std::nullopt;
            }
            text.remove_prefix(static_cast<std::size_t>(rest.data() - text.data()) + i + 1);
            return Tag{known->second, closing, attributes};
        } else if (is_space(before) && !is_space(c) && c != '/' && !is_letter(c)) {
            return std::nullopt;
        } else if (c == '=') {
            assigned = true;
        }
        before = c;
    }
    return std::nullopt;
}

std::string attribute(std::string_view attributes, std::string_view wanted) {
    while (!attributes.empty()) {
        if (is_space(attributes.front()) || attributes.front() == '/') {
            attributes.remove_prefix(1);
            continue;
        }
        const auto name = attributes.substr(0, attributes.find_first_of(" \n="));
        attributes.remove_prefix(name.size());
        if (!attributes.starts_with('=')) {
            continue;
        }
        attributes.remove_prefix(1);
        std::string_view value;
        if (attributes.starts_with('"') || attributes.starts_with('\'')) {
            const auto end = attributes.find(attributes.front(), 1);
            value = attributes.substr(1, end - 1);
            attributes.remove_prefix(std::min(end, attributes.size() - 1) + 1);
        } else {
            value = attributes.substr(0, attributes.find_first_of(" \n"));
            attributes.remove_prefix(value.size());
        }
        if (same_word(name, wanted)) {
            return without_entities(value);
        }
    }
    return {};
}

bool may_open(std::string_view link) {
    // Not files: what a chat message says must not start anything on this computer.
    constexpr std::array<std::string_view, 3> kinds = {"https:", "http:", "mailto:"};
    return std::ranges::any_of(
        kinds, [&](std::string_view kind) { return same_word(link.substr(0, kind.size()), kind); });
}

// Characters that nobody sees, or that change the order of the others.
bool is_hidden(std::uint32_t code) noexcept {
    constexpr std::array<std::pair<std::uint32_t, std::uint32_t>, 17> ranges = {
        {{0x80, 0xa0},
         {0xad, 0xad},
         {0x34f, 0x34f},
         {0x61c, 0x61c},
         {0x115f, 0x1160},
         {0x17b4, 0x17b5},
         {0x180b, 0x180f},
         {0x2000, 0x200f},
         {0x2028, 0x202f},
         {0x205f, 0x206f},
         {0x3000, 0x3000},
         {0x3164, 0x3164},
         {0xfe00, 0xfe0f},
         {0xfeff, 0xfeff},
         {0xffa0, 0xffa0},
         {0xfff0, 0xfffb},
         {0xe0000, 0xe0fff}}};
    return std::ranges::any_of(
        ranges, [&](const auto &range) { return code >= range.first && code <= range.second; });
}

std::uint32_t code_of(std::string_view character) noexcept {
    const auto lead = static_cast<unsigned char>(character.front());
    std::uint32_t code = character.size() == 1 ? lead : lead & (0x7fU >> character.size());
    for (const char next : character.substr(1)) {
        code = code << 6 | (static_cast<unsigned char>(next) & 0x3f);
    }
    return code;
}

// Writes a link so that whoever reads it sees where it leads. A browser opens the
// same page, because it would write these characters as %E2%80%AE itself.
std::string readable_link(std::string_view link) {
    constexpr std::string_view digits = "0123456789ABCDEF";
    // Browsers ignore how many of these come before the name of the site.
    const auto site = link.find_first_not_of("/\\", link.find(':') + 1);
    const auto end =
        link.find_first_of(same_word(link.substr(0, 7), "mailto:") ? "?" : "/\\?#", site);
    std::string result;
    for (std::size_t i = 0; i < link.size();) {
        const auto character = first_character(link.substr(i));
        const auto code = code_of(character);
        // Letters of another alphabet can look like those of a well-known site.
        const bool in_site = i >= site && i < end;
        if (is_hidden(code) || (in_site && (code <= ' ' || code > '~'))) {
            for (const char byte : character) {
                const auto value = static_cast<unsigned char>(byte);
                result += {'%', digits[value >> 4], digits[value & 0xf]};
            }
        } else {
            result += character;
        }
        i += character.size();
    }
    return result;
}

class Writer {
  public:
    explicit Writer(std::size_t limit) : limit_(limit) {}

    // Appends one or more whole characters, or says that there is no room.
    bool add(std::string_view text) {
        if (text.size() > limit_ - result_.text.size()) {
            return false;
        }
        const bool leading = result_.text.empty() && text.size() == 1 && is_space(text.front());
        if (text.empty() || leading) {
            return true;
        }
        const auto begin = static_cast<std::uint16_t>(result_.text.size());
        result_.text += text;
        const auto end = static_cast<std::uint16_t>(result_.text.size());
        auto &marks = result_.marks;
        const auto style = static_cast<std::uint8_t>((depth_[0] > 0 ? MarkedText::bold : 0) |
                                                     (depth_[1] > 0 ? MarkedText::italic : 0) |
                                                     (depth_[2] > 0 ? MarkedText::underline : 0));
        if (style == 0 && link_ == 0) {
            return true;
        }
        if (!marks.empty() && marks.back().end == begin && marks.back().style == style &&
            marks.back().link == link_) {
            marks.back().end = end;
        } else if (marks.size() < MarkedText::max_marks) {
            marks.push_back({begin, end, style, link_});
        }
        return true;
    }

    // Returns whether there is still room.
    bool add(const Tag &tag) {
        switch (tag.kind) {
        case Tag::Kind::line_break:
            return add("\n");
        case Tag::Kind::image: {
            const auto text = attribute(tag.attributes, "alt");
            return add(clean_line(text, limit_ - result_.text.size()));
        }
        case Tag::Kind::link:
            link_ = 0;
            if (!tag.closing) {
                open_link(attribute(tag.attributes, "href"));
            }
            return true;
        default: {
            auto &depth = depth_.at(static_cast<std::size_t>(tag.kind));
            depth = std::max(depth + (tag.closing ? -1 : 1), 0);
            return true;
        }
        }
    }

    MarkedText finish() {
        auto &[text, marks, links] = result_;
        while (!text.empty() && is_space(text.back())) {
            text.pop_back();
        }
        const auto size = static_cast<std::uint16_t>(text.size());
        std::erase_if(marks, [&](const auto &mark) { return mark.begin >= size; });
        if (!marks.empty()) {
            marks.back().end = std::min(marks.back().end, size);
        }
        text.shrink_to_fit();
        marks.shrink_to_fit();
        links.shrink_to_fit();
        return std::move(result_);
    }

  private:
    void open_link(std::string_view wanted) {
        auto &links = result_.links;
        if (wanted.size() > MarkedText::max_link || !may_open(wanted)) {
            return;
        }
        auto address = readable_link(clean_line(wanted, wanted.size()));
        if (address.size() > MarkedText::max_link) {
            return;
        }
        auto found = std::ranges::find(links, address);
        if (found == links.end()) {
            if (links.size() == MarkedText::max_marks) {
                return;
            }
            links.push_back(std::move(address));
            found = links.end() - 1;
        }
        link_ = static_cast<std::uint8_t>(found - links.begin() + 1);
    }

    std::size_t limit_;
    MarkedText result_;
    // How many <b>, <i> and <u> are open.
    std::array<int, 3> depth_{};
    std::uint8_t link_ = 0;
};

} // namespace

MarkedText read_markup(std::string_view markup, std::size_t limit) {
    const auto text = clean_text(markup.substr(0, limit * overhead), limit * overhead);
    std::string_view rest = text;
    Writer writer(limit);
    bool room = true;
    while (room && !rest.empty()) {
        if (rest.front() == '<') {
            if (const auto tag = take_tag(rest)) {
                room = writer.add(*tag);
                continue;
            }
        } else if (rest.front() == '&') {
            if (const auto character = take_entity(rest)) {
                room = writer.add(*character);
                continue;
            }
        }
        const auto character = first_character(rest);
        room = writer.add(character);
        rest.remove_prefix(character.size());
    }
    return writer.finish();
}

} // namespace minnow
