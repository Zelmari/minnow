#include "service/settings.hpp"

#include <algorithm>
#include <cerrno>
#include <cstdlib>
#include <yyjson.h>

namespace minnow {
namespace {

using Document =
    std::unique_ptr<yyjson_doc, decltype([](yyjson_doc *doc) { yyjson_doc_free(doc); })>;

// People may leave comments and trailing commas. Comments are lost on saving.
constexpr yyjson_read_flag lenient =
    YYJSON_READ_ALLOW_COMMENTS | YYJSON_READ_ALLOW_TRAILING_COMMAS | YYJSON_READ_BIGNUM_AS_RAW;
constexpr auto delay = std::chrono::seconds(1);
constexpr std::size_t max_values = 1000;

Result<Document> parse(std::string_view text, yyjson_read_flag flags) {
    yyjson_read_err error{};
    Document document(
        yyjson_read_opts(const_cast<char *>(text.data()), text.size(), flags, nullptr, &error));
    if (!document) {
        const auto line = std::ranges::count(text.substr(0, error.pos), '\n') + 1;
        return failure("line " + std::to_string(line) + ": " + error.msg, EINVAL);
    }
    return document;
}

// Empty if the value cannot be written, which only happens to broken UTF-8.
std::string compact(const yyjson_val *value) {
    std::size_t size = 0;
    char *text = yyjson_val_write(value, YYJSON_WRITE_NOFLAG, &size);
    std::string result(text ? text : "", size);
    std::free(text);
    return result;
}

std::string quoted(std::string_view name) {
    yyjson_val value{};
    unsafe_yyjson_set_strn(&value, name.data(), name.size());
    return compact(&value);
}

bool blank(std::string_view text) {
    return text.find_first_not_of(" \t\r\n") == std::string_view::npos;
}

} // namespace

Settings::Settings(Loop &loop, FileWriter &writer, FileWatcher &watcher, std::string path)
    : writer_(writer), watcher_(watcher), timer_(loop, [this] { save(); }), path_(std::move(path)),
      self_(std::make_shared<Settings *>(this)) {}

Settings::~Settings() {
    save();
    *self_ = nullptr;
}

Source::Field Settings::field(std::string_view name) noexcept {
    std::uint32_t hash = 2166136261;
    for (const char c : name) {
        hash = (hash ^ static_cast<unsigned char>(c)) * 16777619;
    }
    return hash & 0x7fffffff;
}

Settings::Entry *Settings::find(std::string_view name) noexcept {
    const auto entry = std::ranges::find(entries_, name, &Entry::name);
    return entry == entries_.end() ? nullptr : &*entry;
}

std::optional<std::string_view> Settings::get(std::string_view name) {
    load();
    read(field(name));
    const auto *entry = find(name);
    return entry && !entry->json.empty() ? std::optional<std::string_view>(entry->json)
                                         : std::nullopt;
}

std::vector<std::string> Settings::names() {
    load();
    read(names_field);
    std::vector<std::string> result;
    for (const auto &entry : entries_) {
        if (!entry.json.empty()) {
            result.push_back(entry.name);
        }
    }
    return result;
}

Result<void> Settings::set(std::string_view name, std::string_view json) {
    load();
    if (quoted(name).empty()) {
        return failure("Could not save a setting: its name is not valid UTF-8", EINVAL);
    }
    const auto document = parse(json, YYJSON_READ_BIGNUM_AS_RAW);
    if (!document) {
        return failure("Could not save \"" + std::string(name) + "\": it is not valid JSON",
                       EINVAL);
    }
    auto value = compact(yyjson_doc_get_root(document->get()));
    auto *entry = find(name);
    std::size_t size = name.size() + value.size();
    for (const auto &other : entries_) {
        size += &other == entry ? 0 : other.name.size() + other.json.size();
    }
    if (size > limits::settings || (!entry && entries_.size() >= max_values)) {
        return failure("Could not save \"" + std::string(name) + "\": there are too many settings",
                       EFBIG);
    }
    if (!entry) {
        entry = &entries_.emplace_back(std::string(name), std::string(), 0);
    }
    if (entry->json != value) {
        put(*entry, std::move(value));
    }
    return {};
}

void Settings::remove(std::string_view name) {
    load();
    if (auto *entry = find(name); entry && !entry->json.empty()) {
        put(*entry, {});
    }
}

void Settings::put(Entry &entry, std::string json) {
    if (entry.json.empty() != json.empty()) {
        changed(names_field);
    }
    entry.json = std::move(json);
    entry.unsaved = ++last_change_;
    changed(field(entry.name));
    if (!timer_.running()) {
        timer_.start(delay, delay);
    }
}

void Settings::load() {
    if (std::exchange(loaded_, true)) {
        return;
    }
    // Watch first, so that no change is missed. Without a watch, settings still work.
    if (auto watch = watcher_.file(path_, [this] { read_again(); })) {
        watch_ = std::move(*watch);
    }
    read_again();
}

void Settings::read_again() {
    const auto text = read_file(path_, limits::settings);
    if (const auto result = text                          ? merge(*text)
                            : text.error().code == ENOENT ? merge({})
                                                          : std::unexpected(text.error());
        !result) {
        report(result.error());
    }
}

// Takes over what the file says, except for values that are not saved yet.
Result<void> Settings::merge(std::string_view text) {
    const auto document = parse(blank(text) ? "{}" : text, lenient);
    if (!document) {
        return failure(path_ + " has a mistake in " + document.error().message +
                           ". Its values are not used until it is corrected.",
                       EINVAL);
    }
    auto *root = yyjson_doc_get_root(document->get());
    if (!yyjson_is_obj(root)) {
        return failure(path_ + " has to start with { and end with }. Its values are not used "
                               "until it is corrected.",
                       EINVAL);
    }
    if (yyjson_obj_size(root) > max_values) {
        return failure(path_ + " has more than " + std::to_string(max_values) +
                           " values. None of them are used.",
                       EFBIG);
    }
    std::vector<Entry> merged;
    yyjson_val *key = nullptr, *value = nullptr;
    std::size_t index = 0, count = 0;
    yyjson_obj_foreach(root, index, count, key, value) {
        const std::string_view name(yyjson_get_str(key), yyjson_get_len(key));
        const auto known = std::ranges::find(merged, name, &Entry::name);
        if (known != merged.end()) {
            known->json = compact(value);
        } else {
            merged.emplace_back(std::string(name), compact(value), 0);
        }
    }
    for (const auto &entry : entries_) {
        const auto known = std::ranges::find(merged, entry.name, &Entry::name);
        if (entry.unsaved != 0) {
            if (known != merged.end()) {
                *known = entry;
            } else {
                merged.push_back(entry);
            }
        } else if (known == merged.end()) {
            changed(field(entry.name));
            changed(names_field);
        } else if (known->json != entry.json) {
            changed(field(entry.name));
        }
    }
    for (const auto &entry : merged) {
        if (!find(entry.name)) {
            changed(field(entry.name));
            changed(names_field);
        }
    }
    entries_ = std::move(merged);
    return {};
}

void Settings::save() {
    timer_.stop();
    if (std::ranges::none_of(entries_, [](const Entry &entry) { return entry.unsaved != 0; })) {
        return;
    }
    if (const auto old = read_file(path_, limits::settings)) {
        if (!merge(*old)) {
            if (const auto kept = keep_copy(*old); !kept) {
                report(kept.error());
                return;
            }
        }
    } else if (old.error().code != ENOENT) {
        // Something is there, and writing would destroy it.
        report(old.error());
        return;
    }
    writer_.write(path_, text(), [self = self_, change = last_change_](const Result<void> &result) {
        if (*self) {
            (*self)->saved(change, result);
        }
    });
}

void Settings::saved(std::uint32_t change, const Result<void> &result) {
    if (!result) {
        // The next change and the end of Minnow try again.
        report(result.error());
        return;
    }
    for (auto &entry : entries_) {
        if (entry.unsaved <= change) {
            entry.unsaved = 0;
        }
    }
    std::erase_if(entries_,
                  [](const Entry &entry) { return entry.unsaved == 0 && entry.json.empty(); });
}

Result<void> Settings::keep_copy(std::string_view text) const {
    std::string path = path_ + ".broken";
    for (int number = 2; number < 10; ++number) {
        const auto old = read_file(path, limits::settings);
        if (old && *old == text) {
            return {};
        }
        if (!old && old.error().code == ENOENT) {
            break;
        }
        path = path_ + ".broken-" + std::to_string(number);
    }
    return write_file(path, text);
}

std::string Settings::text() const {
    std::string result = "{";
    for (const auto &entry : entries_) {
        if (!entry.json.empty()) {
            result += result.size() > 1 ? ",\n  " : "\n  ";
            result += quoted(entry.name) + ": " + entry.json;
        }
    }
    return result + "\n}\n";
}

void Settings::report(const Error &error) const {
    if (on_problem) {
        on_problem(error);
    }
}

} // namespace minnow
