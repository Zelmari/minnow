#include "service/settings.hpp"

#include "base/pack.hpp"

#include <algorithm>
#include <cerrno>
#include <cstdlib>
#include <thread>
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
// Of names that a config asked for in vain.
constexpr std::size_t longest_missed = 1000;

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

std::string json_quoted(std::string_view name) {
    yyjson_val value{};
    unsafe_yyjson_set_strn(&value, name.data(), name.size());
    return compact(&value);
}

bool blank(std::string_view text) {
    return text.find_first_not_of(" \t\r\n") == std::string_view::npos;
}

// How the file is written. The comma after the last line is taken away.
constexpr std::string_view start = "{";
constexpr std::string_view end = "\n}\n";
void add_line(std::string &text, std::string_view name, std::string_view json) {
    text.append("\n  ").append(json_quoted(name)).append(": ").append(json).append(",");
}

// Of a file with a mistake.
Result<void> keep_copy(const std::string &original, std::string_view text) {
    std::string path = original + ".broken";
    for (int number = 2; number < 10; ++number) {
        const auto old = read_file(path, limits::settings);
        if (old && *old == text) {
            return {};
        }
        if (!old && old.error().code == ENOENT) {
            break;
        }
        path = original + ".broken-" + std::to_string(number);
    }
    return write_file(path, text);
}

} // namespace

Settings::Settings(Loop &loop, FileWriter &writer, FileWatcher &watcher, std::string path)
    : writer_(writer), watcher_(watcher), timer_(loop, [this] { save(); }), path_(std::move(path)),
      self_(std::make_shared<Settings *>(this)),
      inquiry_(
          loop, path_,
          [this]() -> Found {
              // An earlier Minnow may still be busy with saving.
              if (!read_ && still_written(path_)) {
                  if (Errand::inside()) {
                      wait_for_writers(path_);
                  } else {
                      return std::unexpected(Away{path_});
                  }
              }
              return pack(read_file(path_, limits::settings));
          },
          [this](const std::string &found) { take_text(unpack_result(found)); }) {}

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
    load_now();
    read(field(name));
    const auto *entry = find(name);
    if (!read_ && !entry && !missed_.all && !std::ranges::contains(missed_.names, name)) {
        if (missed_.names.size() < max_values && name.size() <= longest_missed) {
            missed_.names.emplace_back(name);
        } else {
            missed_.all = true;
        }
    }
    return entry && !entry->json.empty() ? std::optional<std::string_view>(entry->json)
                                         : std::nullopt;
}

std::vector<std::string> Settings::names() {
    load_now();
    read(names_field);
    missed_.all |= !read_;
    std::vector<std::string> result;
    for (const auto &entry : entries_) {
        if (!entry.json.empty()) {
            result.push_back(entry.name);
        }
    }
    return result;
}

Result<void> Settings::set(std::string_view name, std::string_view json) {
    if (auto allowed = may_change(); !allowed) {
        return allowed;
    }
    if (json_quoted(name).empty()) {
        return failure("Could not save a setting: its name is not valid UTF-8", EINVAL);
    }
    const auto document = parse(json, YYJSON_READ_BIGNUM_AS_RAW);
    if (!document) {
        return failure("Could not save \"" + std::string(name) + "\": it is not valid JSON",
                       EINVAL);
    }
    auto value = compact(yyjson_doc_get_root(document->get()));
    auto *entry = find(name);
    std::string line;
    add_line(line, name, value);
    std::size_t size = start.size() + line.size() + end.size(), values = 1;
    for (const auto &other : entries_) {
        if (&other != entry && !other.json.empty()) {
            line.clear();
            add_line(line, other.name, other.json);
            size += line.size();
            ++values;
        }
    }
    if (size > limits::settings || values > max_values) {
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

Result<void> Settings::remove(std::string_view name) {
    if (auto allowed = may_change(); !allowed) {
        return allowed;
    }
    auto *entry = find(name);
    if (!entry && !read_) {
        // The file may still turn out to have it.
        entry = &entries_.emplace_back(std::string(name), std::string(), 0);
    } else if (!entry || entry->json.empty()) {
        return {};
    }
    put(*entry, {});
    return {};
}

Result<void> Settings::may_change() {
    load(false);
    if (!read_ && (missed_.all || !missed_.names.empty())) {
        load_now();
    }
    const auto refuse = [&](const std::string &why) {
        refused_ = true;
        return failure("Nothing was saved, because that could destroy the settings in " + path_ +
                           ": " + why,
                       EAGAIN);
    };
    if (missed_.wrong) {
        return refuse("they were read late, and the config still uses its defaults. It has to be "
                      "loaded again, which happens by itself unless it has a mistake. Try again "
                      "after that");
    }
    if (read_ || (!missed_.all && missed_.names.empty())) {
        // Whoever did not ask cannot be wrong about them. Saving keeps the others.
        return {};
    }
    return refuse(unread_.empty() ? "their drive does not answer. Try again later"
                                  : unread_ + ". Correct that and try again");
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

void Settings::load(bool now) {
    if (std::exchange(loaded_, true)) {
        return;
    }
    // Watch first, so that no change is missed. Without a watch, settings still work.
    if (auto watch = watcher_.file(path_, [this] { inquiry_.look(); })) {
        watch_ = std::move(*watch);
    }
    waited_ = now;
    inquiry_.look(now);
}

void Settings::load_now() {
    const bool now = !Reactor::current();
    if (!loaded_) {
        load(now);
    } else if (read_ || !now) {
        return;
    } else if (!inquiry_.waiting()) {
        // There was an error, and maybe there is none any more.
        inquiry_.look(true);
    } else if (!std::exchange(waited_, true)) {
        // Only once for each answer, because a config can ask very often.
        inquiry_.wait();
    }
}

void Settings::go_on(Missed missed) {
    missed_ = std::move(missed);
    if (read_ && !missed_.wrong) {
        compare(std::exchange(missed_, {}));
    }
}

void Settings::failed_to_start() {
    if (!std::exchange(refused_, false)) {
        return;
    }
    if (!read_) {
        restart_ = true;
    } else if (on_late) {
        on_late();
    }
}

// Now that the file has been read: is anything there that somebody has missed?
void Settings::compare(const Missed &missed) {
    missed_.wrong |= std::ranges::any_of(entries_, [&](const Entry &entry) {
        return entry.unsaved == 0 &&
               (missed.all || std::ranges::contains(missed.names, entry.name));
    });
    if ((std::exchange(restart_, false) || missed_.wrong) && on_late) {
        on_late();
    }
}

void Settings::take_text(const Result<std::string> &text) {
    waited_ = false;
    if (!text && text.error().code != ENOENT) {
        if (std::exchange(unread_, text.error().message) != text.error().message) {
            report(text.error());
        }
        return;
    }
    unread_.clear();
    const bool first = !std::exchange(read_, true);
    if (!text) {
        take({});
    } else if (!blank(*text)) {
        if (auto file = entries_in(path_, *text)) {
            reported_ = 0;
            take(std::move(*file));
        } else if (const auto hash = std::hash<std::string>{}(*text);
                   std::exchange(reported_, hash) != hash) {
            report(file.error());
        }
    } else if (!entries_.empty()) {
        report({.message = path_ + " is empty. The values from before are kept. To forget "
                                   "them, delete the file.",
                .code = EINVAL});
    }
    if (first) {
        compare(std::exchange(missed_, {}));
    }
}

Result<Settings::Entries> Settings::entries_in(const std::string &path, std::string_view text) {
    const auto document = parse(text, lenient);
    if (!document) {
        return failure(path + " has a mistake in " + document.error().message +
                           ". Its values are not used until it is corrected.",
                       EINVAL);
    }
    auto *root = yyjson_doc_get_root(document->get());
    if (!yyjson_is_obj(root)) {
        return failure(path + " has to start with { and end with }. Its values are not used "
                              "until it is corrected.",
                       EINVAL);
    }
    if (yyjson_obj_size(root) > max_values) {
        return failure(path + " has more than " + std::to_string(max_values) +
                           " values. None of them are used.",
                       EFBIG);
    }
    Entries entries;
    yyjson_val *key = nullptr, *value = nullptr;
    std::size_t index = 0, count = 0;
    yyjson_obj_foreach(root, index, count, key, value) {
        const std::string_view name(yyjson_get_str(key), yyjson_get_len(key));
        const auto known = std::ranges::find(entries, name, &Entry::name);
        if (known != entries.end()) {
            known->json = compact(value);
        } else {
            entries.emplace_back(std::string(name), compact(value), 0);
        }
    }
    return entries;
}

// Puts what was changed here over what the file says.
void Settings::add_unsaved(Entries &file, const Entries &ours) {
    for (const auto &entry : ours) {
        if (entry.unsaved != 0) {
            const auto known = std::ranges::find(file, entry.name, &Entry::name);
            if (known != file.end()) {
                *known = entry;
            } else {
                file.push_back(entry);
            }
        }
    }
}

// Nobody tells when a drive that was given up has written the file after all. Our
// values must not go over later ones of somebody else then.
void Settings::forget_saved(const Entries &file) {
    for (auto &entry : entries_) {
        const auto saved = std::ranges::find(file, entry.name, &Entry::name);
        if (entry.unsaved <= given_up_ &&
            entry.json == (saved == file.end() ? std::string() : saved->json)) {
            entry.unsaved = 0;
        }
    }
}

void Settings::take(Entries file) {
    forget_saved(file);
    add_unsaved(file, entries_);
    for (const auto &entry : entries_) {
        const auto known = std::ranges::find(file, entry.name, &Entry::name);
        if (known == file.end()) {
            changed(field(entry.name));
            changed(names_field);
        } else if (known->json != entry.json) {
            changed(field(entry.name));
        }
    }
    for (const auto &entry : file) {
        if (!find(entry.name)) {
            changed(field(entry.name));
            changed(names_field);
        }
    }
    entries_ = std::move(file);
}

void Settings::save() {
    timer_.stop();
    if (std::ranges::none_of(entries_, [](const Entry &entry) { return entry.unsaved != 0; })) {
        return;
    }
    // This runs in the process of the writer, with a copy of everything it needs.
    auto change = [path = path_, ours = entries_](Result<std::string> old) {
        return new_text(path, ours, std::move(old));
    };
    writer_.update(path_, std::move(change), limits::settings,
                   [self = self_, last = last_change_](const Result<void> &result) {
                       if (*self) {
                           (*self)->saved(last, result);
                       }
                   });
}

Result<std::string> Settings::new_text(const std::string &path, const Entries &ours,
                                       Result<std::string> old) {
    // Somebody may be about to write into an empty file.
    for (int i = 0; old && blank(*old) && i < 20; ++i) {
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
        old = read_file(path, limits::settings);
    }
    if (!old && old.error().code != ENOENT) {
        // Something is there, and writing would destroy it.
        return old;
    }
    Entries entries = ours;
    if (old && !blank(*old)) {
        if (auto file = entries_in(path, *old)) {
            add_unsaved(*file, ours);
            entries = std::move(*file);
        } else if (const auto kept = keep_copy(path, *old); !kept) {
            return std::unexpected(kept.error());
        }
    }
    std::string result(start);
    std::size_t values = 0;
    for (const auto &entry : entries) {
        if (!entry.json.empty()) {
            add_line(result, entry.name, entry.json);
            ++values;
        }
    }
    if (values > 0) {
        result.pop_back(); // the last comma
    }
    result += end;
    if (values > max_values || result.size() > limits::settings) {
        return failure("Could not write " + path + ": there are too many settings", EFBIG);
    }
    return result;
}

void Settings::saved(std::uint32_t change, const Result<void> &result) {
    if (!result) {
        // The next change and the end of Minnow try again.
        if (result.error().code == ETIMEDOUT) {
            given_up_ = change;
        }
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
    if (!watch_) {
        inquiry_.look();
    }
}

void Settings::report(const Error &error) const {
    if (on_problem) {
        on_problem(error);
    }
}

} // namespace minnow
