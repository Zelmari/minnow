#include "service/desktop_entry.hpp"

#include "base/limits.hpp"
#include "base/utf8.hpp"

#include <algorithm>
#include <array>
#include <charconv>
#include <cstdlib>

namespace minnow {
namespace {

constexpr std::string_view spaces = " \t\r";

std::string_view trim(std::string_view text) {
    text.remove_prefix(std::min(text.find_first_not_of(spaces), text.size()));
    text.remove_suffix(text.size() - (text.find_last_not_of(spaces) + 1));
    return text;
}

// Undoes \s, \n and so on. Splits at semicolons if asked.
std::vector<std::string> split(std::string_view text, char separator) {
    std::vector<std::string> parts(1);
    for (std::size_t i = 0; i < text.size(); ++i) {
        if (text[i] == separator && separator != 0) {
            parts.emplace_back();
        } else if (text[i] == '\\' && i + 1 < text.size()) {
            const char next = text[++i];
            switch (next) {
            case 's':
                parts.back() += ' ';
                break;
            case 'n':
                parts.back() += '\n';
                break;
            case 't':
                parts.back() += '\t';
                break;
            case 'r':
                parts.back() += '\r';
                break;
            default:
                if (next != '\\' && next != separator) {
                    parts.back() += '\\';
                }
                parts.back() += next;
            }
        } else {
            parts.back() += text[i];
        }
    }
    std::erase(parts, "");
    return parts;
}

std::string unescape(std::string_view text) {
    auto parts = split(text, 0);
    return parts.empty() ? std::string() : std::move(parts[0]);
}

// The values of one group. For translated keys only the best one counts.
class Group {
  public:
    Group(std::string_view text, std::string_view name, std::span<const std::string> languages) {
        bool inside = false;
        while (!text.empty()) {
            const auto end = std::min(text.find('\n'), text.size());
            const auto line = trim(text.substr(0, end));
            text.remove_prefix(std::min(end + 1, text.size()));
            if (line.starts_with('[')) {
                if (inside) {
                    return;
                }
                inside = line.ends_with(']') && line.substr(1, line.size() - 2) == name;
                found_ = found_ || inside;
                continue;
            }
            const auto equals = line.find('=');
            if (!inside || line.starts_with('#') || equals == std::string_view::npos) {
                continue;
            }
            auto key = trim(line.substr(0, equals));
            std::size_t rank = languages.size();
            if (const auto bracket = key.find('['); bracket != std::string_view::npos) {
                const auto language = key.substr(bracket + 1, key.size() - bracket - 2);
                rank = static_cast<std::size_t>(std::ranges::find(languages, language) -
                                                languages.begin());
                if (rank == languages.size() || !key.ends_with(']')) {
                    continue;
                }
                key = key.substr(0, bracket);
            }
            const auto known = std::ranges::find(values_, key, &Value::key);
            if (known == values_.end()) {
                values_.push_back({key, trim(line.substr(equals + 1)), rank});
            } else if (rank < known->rank) {
                known->text = trim(line.substr(equals + 1));
                known->rank = rank;
            }
        }
    }

    explicit operator bool() const noexcept { return found_; }
    std::string_view raw(std::string_view key) const {
        const auto value = std::ranges::find(values_, key, &Value::key);
        return value == values_.end() ? std::string_view() : value->text;
    }
    std::string text(std::string_view key) const { return unescape(raw(key)); }
    std::string line(std::string_view key, std::size_t limit) const {
        return clean_line(text(key), limit);
    }
    std::vector<std::string> list(std::string_view key) const { return split(raw(key), ';'); }
    bool yes(std::string_view key) const { return raw(key) == "true"; }

  private:
    struct Value {
        std::string_view key;
        std::string_view text;
        std::size_t rank;
    };
    std::vector<Value> values_;
    bool found_ = false;
};

bool share_one(const std::vector<std::string> &some, std::span<const std::string> others) {
    return std::ranges::any_of(
        some, [&](const auto &item) { return std::ranges::contains(others, item); });
}

// The path of a file:// URL. Everything else stays as it is.
std::string local_path(const std::string &target) {
    std::string_view rest = target;
    if (!rest.starts_with("file://")) {
        return target;
    }
    rest.remove_prefix(7);
    rest.remove_prefix(std::min(rest.find('/'), rest.size()));
    std::string path;
    for (std::size_t i = 0; i < rest.size(); ++i) {
        unsigned code = 0;
        if (rest[i] == '%' && i + 2 < rest.size() &&
            std::from_chars(rest.data() + i + 1, rest.data() + i + 3, code, 16).ptr ==
                rest.data() + i + 3 &&
            code != 0) {
            path += static_cast<char>(code);
            i += 2;
        } else {
            path += rest[i];
        }
    }
    return path;
}

Result<std::vector<std::string>> split_exec(std::string_view exec) {
    std::vector<std::string> arguments;
    bool open = false; // an argument has begun
    for (std::size_t i = 0; i < exec.size(); ++i) {
        const char c = exec[i];
        if (c == ' ' || c == '\t' || c == '\n') {
            open = false;
            continue;
        }
        if (!open) {
            arguments.emplace_back();
            open = true;
        }
        auto &argument = arguments.back();
        if (c != '"') {
            // Not allowed here, but some files escape spaces like a shell.
            argument += c == '\\' && i + 1 < exec.size() ? exec[++i] : c;
            continue;
        }
        for (++i; i < exec.size() && exec[i] != '"'; ++i) {
            if (exec[i] == '\\' && i + 1 < exec.size()) {
                ++i;
            }
            argument += exec[i];
        }
        if (i >= exec.size()) {
            return failure("A quote is missing in its command: " + std::string(exec));
        }
    }
    return arguments;
}

} // namespace

std::optional<DesktopEntry> DesktopEntry::parse(std::string_view text,
                                                std::span<const std::string> languages,
                                                std::span<const std::string> desktops) {
    const Group main(text, "Desktop Entry", languages);
    if (!main || main.raw("Type") != "Application") {
        return std::nullopt;
    }
    DesktopEntry entry;
    entry.name = main.line("Name", limits::name);
    entry.generic_name = main.line("GenericName", limits::name);
    entry.comment = main.line("Comment", limits::window_title);
    for (const auto &word : main.list("Keywords")) {
        if (entry.keywords.size() < 64) {
            entry.keywords.push_back(clean_line(word, limits::name));
        }
    }
    entry.icon = main.line("Icon", limits::window_title);
    entry.exec = main.text("Exec");
    entry.try_exec = main.text("TryExec");
    entry.folder = main.text("Path");
    entry.window_class = main.line("StartupWMClass", limits::app_id);
    entry.terminal = main.yes("Terminal");
    entry.hidden = main.yes("Hidden");
    const auto only = main.list("OnlyShowIn");
    entry.no_display = main.yes("NoDisplay") || entry.name.empty() ||
                       (!only.empty() && !share_one(only, desktops)) ||
                       share_one(main.list("NotShowIn"), desktops);
    for (const auto &id : main.list("Actions")) {
        const Group action(text, "Desktop Action " + id, languages);
        auto name = action.line("Name", limits::name);
        if (!name.empty() && entry.actions.size() < 32) {
            entry.actions.push_back({id, std::move(name), action.line("Icon", limits::window_title),
                                     action.text("Exec")});
        }
    }
    return entry;
}

std::vector<std::string> languages_from_environment() {
    const auto get = [](const char *name) {
        const char *value = std::getenv(name);
        return std::string_view(value ? value : "");
    };
    auto locale = get("LC_ALL");
    locale = locale.empty() ? get("LC_MESSAGES") : locale;
    locale = locale.empty() ? get("LANG") : locale;
    std::vector<std::string> languages;
    if (locale.empty() || locale == "C" || locale == "POSIX" || locale.starts_with("C.")) {
        return languages;
    }
    const auto add = [&](std::string_view name) {
        // language_COUNTRY.encoding@variant
        std::string variant(name.substr(std::min(name.find('@'), name.size())));
        name = name.substr(0, name.find_first_of(".@"));
        const std::string language(name.substr(0, name.find('_')));
        for (auto &next :
             {std::string(name) + variant, std::string(name), language + variant, language}) {
            if (!next.empty() && !std::ranges::contains(languages, next)) {
                languages.push_back(next);
            }
        }
    };
    // A list of languages that the user prefers, as gettext reads it.
    auto list = get("LANGUAGE");
    while (!list.empty() && languages.size() < 32) {
        const auto end = std::min(list.find(':'), list.size());
        add(list.substr(0, end));
        list.remove_prefix(std::min(end + 1, list.size()));
    }
    add(locale);
    return languages;
}

Result<std::vector<std::vector<std::string>>> expand_exec(std::string_view exec,
                                                          const DesktopEntry &entry,
                                                          const std::string &path,
                                                          std::span<const std::string> targets) {
    const auto parts = split_exec(exec);
    if (!parts) {
        return std::unexpected(parts.error());
    }
    const auto uses = [&](std::string_view codes) {
        return std::ranges::any_of(*parts, [&](const std::string &part) {
            for (auto at = part.find('%');
                 at != std::string::npos && at + 1 < part.size();
                 at = part.find('%', at + 2)) {
                if (codes.contains(part[at + 1])) {
                    return true;
                }
            }
            return false;
        });
    };
    // An app that does not say how to open files gets them at the end.
    const bool each = uses("fu") && targets.size() > 1;
    const bool append = !uses("fuFU");
    std::vector<std::vector<std::string>> commands(each ? targets.size() : 1);
    for (std::size_t number = 0; number < commands.size(); ++number) {
        auto &arguments = commands[number];
        for (const auto &part : *parts) {
            if (part == "%F" || part == "%U") {
                for (const auto &target : targets) {
                    arguments.push_back(part == "%F" ? local_path(target) : target);
                }
                continue;
            }
            if (part == "%i") {
                if (!entry.icon.empty()) {
                    arguments.insert(arguments.end(), {"--icon", entry.icon});
                }
                continue;
            }
            std::string text;
            bool code = false;
            for (std::size_t i = 0; i < part.size(); ++i) {
                if (part[i] != '%' || i + 1 == part.size()) {
                    text += part[i];
                    continue;
                }
                code = true;
                switch (part[++i]) {
                case '%':
                    text += '%';
                    break;
                case 'f':
                    text += number < targets.size() ? local_path(targets[number]) : "";
                    break;
                case 'u':
                    text += number < targets.size() ? targets[number] : "";
                    break;
                case 'c':
                    text += entry.name;
                    break;
                case 'k':
                    text += path;
                    break;
                default:
                    break;
                }
            }
            // Without a file, "%f" is no argument at all.
            if (!text.empty() || !code) {
                arguments.push_back(std::move(text));
            }
        }
        if (arguments.empty() || arguments[0].empty()) {
            return failure("It does not say which program to start");
        }
        if (append) {
            for (const auto &target : targets) {
                arguments.push_back(local_path(target));
            }
        }
    }
    return commands;
}

} // namespace minnow
