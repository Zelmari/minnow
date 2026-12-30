#include "script/doc.hpp"

#include "base/fd.hpp"
#include "script/suggest.hpp"

#include <algorithm>
#include <array>
#include <cctype>
#include <cerrno>
#include <cstdio>
#include <fcntl.h>
#include <memory>
#include <sys/stat.h>
#include <unistd.h>
#include <utility>

namespace minnow::script {
namespace {

Result<std::string> read_text(const std::string &path) {
    const Fd file(open(path.c_str(), O_RDONLY | O_CLOEXEC));
    struct stat info{};
    if (!file || fstat(file.get(), &info) != 0) {
        return system_failure("Could not read " + path, errno);
    }
    constexpr off_t largest = 16 << 20;
    if (!S_ISREG(info.st_mode) || info.st_size > largest) {
        return failure("Could not read " + path + ": it is not a normal file");
    }
    std::string text(static_cast<std::size_t>(info.st_size), '\0');
    std::size_t size = 0;
    while (size < text.size()) {
        const auto part = read(file.get(), text.data() + size, text.size() - size);
        if (part < 0 && errno != EINTR) {
            return system_failure("Could not read " + path, errno);
        }
        if (part == 0) {
            break;
        }
        size += static_cast<std::size_t>(std::max<ssize_t>(part, 0));
    }
    text.resize(size);
    return text;
}

// The page to start with. It names the usual folder, but the docs may be in another.
Result<std::string> read_agents(const std::string &data) {
    auto text = read_text(data + "/AGENTS.md");
    constexpr std::string_view usual = "/usr/share/minnow";
    for (auto at = text ? text->find(usual) : std::string::npos; at != std::string::npos;
         at = text->find(usual, at + data.size())) {
        text->replace(at, usual.size(), data);
    }
    return text;
}

// Tools of AI agents cut off what is longer than about 30 KB.
constexpr std::size_t longest_part = 24 << 10;

// A heading, or a line such as "- `gap`: number. ...".
struct Entry {
    std::string_view name; // "minnow.battery", "timer:stop", "gap" or "Looks"
    std::size_t begin = 0; // in the reference
    std::size_t end = 0;
    std::size_t level = 0;  // 1 for "#", 0 for a line of a list
    std::size_t parent = 0; // the entry it is in, counted from 1
};

std::string_view heading_name(std::string_view title) {
    if (!title.starts_with('`')) {
        return title;
    }
    title.remove_prefix(1);
    return title.substr(0, title.find_first_of("`( {"));
}

std::vector<Entry> read_entries(std::string_view text) {
    std::vector<Entry> entries;
    std::array<std::size_t, 7> open{}; // the latest heading of each level, from 1
    bool in_code = false;
    for (std::size_t at = 0; at < text.size();) {
        const auto end = std::min(text.find('\n', at), text.size());
        const auto line = text.substr(at, end - at);
        const auto level = std::min(line.find_first_not_of('#'), line.size());
        if (line.starts_with("```")) {
            in_code = !in_code;
        } else if (!in_code && level > 0 && level < open.size() && line.size() > level + 1) {
            for (auto i = level; i < open.size(); ++i) {
                if (open[i] != 0) {
                    entries[open[i] - 1].end = at;
                    open[i] = 0;
                }
            }
            const auto parent = std::ranges::max(open);
            entries.push_back(
                {heading_name(line.substr(level + 1)), at, text.size(), level, parent});
            open[level] = entries.size();
        } else if (!in_code && line.starts_with("- `")) {
            const auto name = line.substr(3, line.find('`', 3) - 3);
            entries.push_back({name, at, end, 0, std::ranges::max(open)});
        }
        at = end + 1;
    }
    return entries;
}

std::string text_of(std::string_view reference, const Entry &entry) {
    auto text = std::string(reference.substr(entry.begin, entry.end - entry.begin));
    text.erase(text.find_last_not_of('\n') + 1);
    return text + "\n";
}

bool is_inside(const std::vector<Entry> &entries, std::size_t entry, std::size_t outer) {
    while (entry != 0 && entry != outer) {
        entry = entries[entry - 1].parent;
    }
    return entry == outer;
}

// The paragraph below a heading, or nothing if something else is there.
std::string_view first_paragraph(std::string_view reference, const Entry &entry) {
    auto text = reference.substr(entry.begin, entry.end - entry.begin);
    text.remove_prefix(std::min(text.find('\n'), text.size()));
    text.remove_prefix(std::min(text.find_first_not_of('\n'), text.size()));
    text = text.substr(0, text.find('\n'));
    const bool is_text = !text.empty() && std::string_view("#`|-<").find(text[0]) == text.npos;
    return is_text ? text : std::string_view{};
}

// What is in a part that is too long to print: its beginning, and one line for
// each heading in it with the names it explains. outer: its number from 1.
std::string outline(std::string_view reference, const std::vector<Entry> &entries,
                    std::size_t outer) {
    const auto &whole = entries[outer - 1];
    std::string result;
    for (std::size_t i = outer; i < entries.size() && is_inside(entries, i + 1, outer); ++i) {
        const auto &entry = entries[i];
        if (entry.level == 0) {
            const bool first = entries[i - 1].level != 0;
            result += (first ? "  `" : ", `") + std::string(entry.name) + "`";
            if (i + 1 == entries.size() || entries[i + 1].level != 0) {
                result += '\n';
            }
            continue;
        }
        if (result.empty()) {
            auto beginning = whole;
            beginning.end = entry.begin;
            result = text_of(reference, beginning) +
                     "\n**This part is long, so here is only what is in it.** \"minnow doc NAME\" "
                     "prints one of these. Quote names with spaces.\n\n";
        }
        const auto about = first_paragraph(reference, entry);
        result += std::string(entry.level, '#') + " " + std::string(entry.name) + "\n";
        result += about.empty() ? "" : std::string(about) + "\n";
    }
    return result;
}

std::string lower(std::string_view text) {
    std::string result(text);
    std::ranges::transform(result, result.begin(), [](unsigned char c) {
        return c == ':' ? '.' : static_cast<char>(std::tolower(c));
    });
    return result;
}

// The whole name, with what it belongs to: "battery.percent" or "ui.gap".
bool belongs_to(const std::vector<Entry> &entries, const Entry &entry, std::string_view owner) {
    for (auto parent = entry.parent; parent != 0; parent = entries[parent - 1].parent) {
        const auto name = lower(entries[parent - 1].name);
        if (name == owner || name == "minnow." + std::string(owner)) {
            return true;
        }
    }
    return false;
}

// Elements only name the options that not all of them have. This explains them.
std::string own_options(std::string_view reference, const std::vector<Entry> &entries,
                        std::string_view text) {
    constexpr std::string_view mark = "\nOptions that not all elements have: ";
    const auto at = text.find(mark);
    if (at == std::string_view::npos) {
        return {};
    }
    auto names = text.substr(at + mark.size());
    names = names.substr(0, names.find('\n'));
    std::string result;
    while (names.contains('`')) {
        names.remove_prefix(names.find('`') + 1);
        const auto name = names.substr(0, names.find('`'));
        names.remove_prefix(std::min(name.size() + 1, names.size()));
        for (const auto &entry : entries) {
            if (entry.level == 0 && entry.name == name &&
                belongs_to(entries, entry, "options of elements")) {
                result += text_of(reference, entry);
            }
        }
    }
    return result.empty() ? result : "\n" + result;
}

Result<bool> write_new(const std::string &path, std::string_view text) {
    const Fd file(open(path.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0644));
    if (!file) {
        if (errno == EEXIST) {
            return false;
        }
        return system_failure("Could not write " + path, errno);
    }
    while (!text.empty()) {
        const auto written = write(file.get(), text.data(), text.size());
        if (written < 0) {
            if (errno == EINTR) {
                continue;
            }
            return system_failure("Could not write " + path, errno);
        }
        text.remove_prefix(static_cast<std::size_t>(written));
    }
    return true;
}

Result<void> make_folders(const std::string &path) {
    for (std::size_t at = 1; at != std::string::npos;) {
        at = path.find('/', at);
        const auto part = path.substr(0, at);
        if (mkdir(part.c_str(), 0755) != 0 && errno != EEXIST) {
            return system_failure("Could not create " + part, errno);
        }
        at = at == std::string::npos ? at : at + 1;
    }
    return {};
}

// For the Lua language server, so that editors know all names.
std::string editor_settings(const std::string &data) {
    return "{\n  \"runtime.version\": \"Lua 5.5\",\n  \"workspace.checkThirdParty\": false,\n"
           "  \"workspace.library\": [\"" +
           data + "/library\"]\n}\n";
}

} // namespace

Result<std::string> find_in_reference(std::string_view reference, std::string_view name) {
    if (name.empty()) {
        return std::string(reference);
    }
    const auto entries = read_entries(reference);
    const auto wanted = lower(name);
    // "windows" is a module and "Windows" a heading in another one.
    const auto found = [&] {
        const auto module = "minnow." + std::string(name);
        const auto exact = std::ranges::find_if(entries, [&](const Entry &entry) {
            return entry.level > 0 && (entry.name == name || entry.name == module);
        });
        return exact != entries.end()
                   ? exact
                   : std::ranges::find_if(entries, [&](const Entry &entry) {
                         const auto known = lower(entry.name);
                         return entry.level > 0 && (known == wanted || known == "minnow." + wanted);
                     });
    }();
    if (found != entries.end()) {
        const auto &entry = *found;
        if (entry.end - entry.begin > longest_part) {
            const auto number = static_cast<std::size_t>(found - entries.begin()) + 1;
            if (auto short_text = outline(reference, entries, number); !short_text.empty()) {
                return short_text;
            }
        }
        const auto text = text_of(reference, entry);
        return text + own_options(reference, entries, text);
    }
    // Lines in lists: "gap", "ui.gap" or "battery.percent". The same name can be in
    // several places.
    const auto dot = wanted.rfind('.');
    const auto owner = dot == std::string::npos ? std::string{} : wanted.substr(0, dot);
    const auto last = dot == std::string::npos ? wanted : wanted.substr(dot + 1);
    std::string result;
    std::size_t place = 0;
    for (const auto &entry : entries) {
        if (entry.level != 0 || lower(entry.name) != last ||
            (!owner.empty() && !belongs_to(entries, entry, owner))) {
            continue;
        }
        if (entry.parent != place) {
            place = entry.parent;
            std::string path;
            for (auto parent = place; parent != 0; parent = entries[parent - 1].parent) {
                path = std::string(entries[parent - 1].name) + (path.empty() ? "" : " > ") + path;
            }
            result += (result.empty() ? "" : "\n") + path + "\n";
        }
        result += text_of(reference, entry);
    }
    if (!result.empty()) {
        return result;
    }
    Suggestion suggestion(name);
    for (const auto &entry : entries) {
        suggestion.consider(entry.name);
        if (entry.name.starts_with("minnow.")) {
            suggestion.consider(entry.name.substr(7), entry.name);
        }
    }
    return failure("The reference has nothing about '" + std::string(name) + "'." +
                   suggestion.question());
}

Result<std::string> find_doc(const std::string &data, std::string_view name) {
    if (name.empty()) {
        return read_agents(data);
    }
    const auto reference = read_text(data + "/reference.md");
    if (!reference) {
        return std::unexpected(reference.error());
    }
    auto found = find_in_reference(*reference, name);
    if (found) {
        return found;
    }
    for (const std::string page :
         {"values", "drawing", "layout", "styling", "files", "example-configs"}) {
        const auto text = read_text(data + "/guide/" + page + ".md");
        if (!text) {
            return std::unexpected(text.error());
        }
        const auto entries = read_entries(*text);
        const auto wanted = lower(name) == page ? lower(entries.front().name) : lower(name);
        const bool known = std::ranges::any_of(entries, [&](const Entry &entry) {
            return entry.level > 0 && lower(entry.name) == wanted;
        });
        if (known) {
            return find_in_reference(*text, wanted);
        }
    }
    return found;
}

Result<std::vector<std::string>> init_config(const std::string &data, const std::string &folder) {
    const auto config = read_text(data + "/starter/init.lua");
    const auto agents = read_agents(data);
    if (!config || !agents) {
        return std::unexpected(config ? agents.error() : config.error());
    }
    if (const auto made = make_folders(folder); !made) {
        return std::unexpected(made.error());
    }
    const std::array files{
        std::pair{"init.lua", *config},
        std::pair{"AGENTS.md", *agents},
        std::pair{".luarc.json", editor_settings(data)},
    };
    std::vector<std::string> done;
    for (const auto &[name, text] : files) {
        const auto path = folder + "/" + name;
        const auto written = write_new(path, text);
        if (!written) {
            return std::unexpected(written.error());
        }
        done.push_back((*written ? "Wrote " : "Kept ") + path);
    }
    return done;
}

} // namespace minnow::script
