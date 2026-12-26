#include "service/apps.hpp"

#include "service/app_search.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdlib>
#include <ctime>
#include <dirent.h>
#include <malloc.h>
#include <sys/stat.h>
#include <unistd.h>
#include <yyjson.h>

namespace minnow {
namespace {

constexpr std::size_t most_apps = 5000;
constexpr std::size_t most_remembered = 500;
constexpr std::size_t largest_entry = std::size_t{1} << 20;
constexpr int most_depth = 8;
constexpr double half_life = 14.0 * 24 * 60 * 60;

std::string variable(const char *name) {
    const char *value = std::getenv(name);
    return value ? value : "";
}

std::vector<std::string> split(std::string_view text, char separator) {
    std::vector<std::string> parts;
    while (!text.empty()) {
        const auto end = std::min(text.find(separator), text.size());
        if (end > 0) {
            parts.emplace_back(text.substr(0, end));
        }
        text.remove_prefix(std::min(end + 1, text.size()));
    }
    return parts;
}

std::string home() {
    auto folder = variable("HOME");
    return folder.empty() ? "/" : folder;
}

bool is_program(const std::string &path) {
    struct stat info{};
    return stat(path.c_str(), &info) == 0 && S_ISREG(info.st_mode) &&
           access(path.c_str(), X_OK) == 0;
}

bool has_program(const std::string &name) {
    if (name.contains('/')) {
        return is_program(name);
    }
    const auto folders = split(variable("PATH"), ':');
    return std::ranges::any_of(folders,
                               [&](const auto &folder) { return is_program(folder + '/' + name); });
}

bool is_folder(const std::string &path) {
    struct stat info{};
    return stat(path.c_str(), &info) == 0 && S_ISDIR(info.st_mode);
}

std::vector<std::string> names_in(const std::string &folder) {
    std::vector<std::string> names;
    const std::unique_ptr<DIR, decltype([](DIR *dir) { closedir(dir); })> entries(
        opendir(folder.c_str()));
    while (const auto *entry = entries ? readdir(entries.get()) : nullptr) {
        if (entry->d_name[0] != '.' && names.size() < most_apps) {
            names.emplace_back(entry->d_name);
        }
    }
    std::ranges::sort(names);
    return names;
}

std::int64_t today() {
    return static_cast<std::int64_t>(std::time(nullptr));
}

App describe(const std::string &id, const DesktopEntry &entry) {
    App app{.id = id,
            .name = entry.name,
            .description = entry.generic_name.empty() ? entry.comment : entry.generic_name,
            .icon = entry.icon,
            .actions = {}};
    for (const auto &action : entry.actions) {
        app.actions.push_back({action.id, action.name, action.icon});
    }
    return app;
}

} // namespace

Apps::Options Apps::Options::from_environment() {
    Options options;
    auto user = variable("XDG_DATA_HOME");
    auto shared = variable("XDG_DATA_DIRS");
    options.folders.push_back((user.empty() ? home() + "/.local/share" : user) + "/applications");
    for (const auto &folder : split(shared.empty() ? "/usr/local/share:/usr/share" : shared, ':')) {
        if (auto path = folder + "/applications"; !std::ranges::contains(options.folders, path)) {
            options.folders.push_back(std::move(path));
        }
    }
    const auto state = variable("XDG_STATE_HOME");
    options.history = (state.empty() ? home() + "/.local/state" : state) + "/minnow/apps.json";
    options.languages = languages_from_environment();
    options.desktops = split(variable("XDG_CURRENT_DESKTOP"), ':');
    return options;
}

Apps::Apps(Loop &loop, Commands &commands, Options options)
    : loop_(loop), commands_(commands), options_(std::move(options)), watcher_(loop),
      writer_(loop) {}

Apps::~Apps() = default;

const std::vector<App> &Apps::all() {
    read(apps_field);
    return apps_;
}

std::vector<const App *> Apps::search(std::string_view typed, std::size_t most) {
    read(apps_field);
    const auto plain = plain_letters(typed.substr(0, 256));
    struct Hit {
        double score;
        const App *app;
    };
    std::vector<Hit> hits;
    for (const auto &item : items_) {
        if (const auto match = match_app(plain, item.name, item.other)) {
            // An app in daily use beats a slightly better name.
            hits.push_back(
                {*match + std::min(25.0, 8 * std::log2(1 + item.uses)), &apps_[item.app]});
        }
    }
    // Among equals, the order stays: most used first, then by name.
    std::ranges::stable_sort(hits, std::greater(), &Hit::score);
    std::vector<const App *> result;
    result.reserve(std::min(most, hits.size()));
    for (const auto &hit : hits) {
        if (result.size() == most) {
            break;
        }
        result.push_back(hit.app);
    }
    return result;
}

void Apps::start() {
    running_ = true;
    load_history();
    scan();
}

void Apps::stop() noexcept {
    running_ = false;
    watches_.clear();
    apps_ = std::vector<App>();
    items_ = std::vector<Item>();
    drop_history();
    // The list was in many small pieces, which the allocator would keep.
    malloc_trim(0);
}

void Apps::scan() {
    apps_.clear();
    items_.clear();
    watches_.clear();
    Seen seen;
    for (const auto &folder : options_.folders) {
        scan_folder(folder, "", 0, seen);
    }
    sort();
}

void Apps::scan_folder(const std::string &folder, const std::string &prefix, int depth,
                       Seen &seen) {
    struct stat info{};
    if (stat(folder.c_str(), &info) == 0 &&
        !seen.folders.emplace(info.st_dev, info.st_ino).second) {
        return;
    }
    // Watch first, so that nothing is missed in between.
    auto watch = watcher_.folder(folder, [this] {
        scan();
        changed(apps_field);
    });
    if (watch) {
        watches_.push_back(std::move(*watch));
    } else if (on_problem) {
        on_problem(watch.error());
    }
    for (const auto &name : names_in(folder)) {
        const auto path = folder + '/' + name;
        auto id = prefix + name;
        if (!name.ends_with(".desktop")) {
            if (depth < most_depth && is_folder(path)) {
                scan_folder(path, id + '-', depth + 1, seen);
            }
            continue;
        }
        const auto place = std::ranges::lower_bound(seen.ids, id);
        if (seen.ids.size() >= most_apps || (place != seen.ids.end() && *place == id)) {
            continue;
        }
        seen.ids.insert(place, id);
        const auto found = read_entry(std::move(id), path);
        if (found && !found->entry.hidden && !found->entry.no_display &&
            (found->entry.try_exec.empty() || has_program(found->entry.try_exec))) {
            add(found->id, found->entry);
        }
    }
}

void Apps::add(const std::string &id, const DesktopEntry &entry) {
    std::string other = entry.generic_name;
    for (const auto &word : entry.keywords) {
        other += '\n' + word;
    }
    // The program without its folder and arguments.
    auto program = std::string_view(entry.exec).substr(0, entry.exec.find(' '));
    program = program.substr(program.rfind('/') + 1);
    other += '\n' + std::string(program);
    std::string plain;
    for (const auto &line : split(other, '\n')) {
        plain += (plain.empty() ? "" : "\n") + plain_letters(line);
    }
    items_.push_back({apps_.size(), 0, plain_letters(entry.name), std::move(plain)});
    apps_.push_back(describe(id, entry));
}

void Apps::sort() {
    const auto time = today();
    for (auto &item : items_) {
        const auto uses = history_->find(apps_[item.app].id);
        item.uses = uses == history_->end() ? 0 : uses->second.now(time);
    }
    std::ranges::sort(items_, [&](const Item &a, const Item &b) {
        return std::tuple(-a.uses, std::string_view(a.name), std::string_view(apps_[a.app].id)) <
               std::tuple(-b.uses, std::string_view(b.name), std::string_view(apps_[b.app].id));
    });
    std::vector<App> sorted;
    sorted.reserve(apps_.size());
    for (auto &item : items_) {
        sorted.push_back(std::move(apps_[item.app]));
        item.app = sorted.size() - 1;
    }
    apps_ = std::move(sorted);
    items_.shrink_to_fit();
}

std::optional<Apps::Found> Apps::read_entry(std::string id, std::string path) const {
    const auto text = read_file(path, largest_entry);
    auto entry =
        text ? DesktopEntry::parse(*text, options_.languages, options_.desktops) : std::nullopt;
    if (!entry) {
        return std::nullopt;
    }
    return Found{std::move(id), std::move(path), std::move(*entry)};
}

// "kde-konsole.desktop" can also be "kde/konsole.desktop".
std::string Apps::find_file(const std::string &folder, std::string_view id, int depth) const {
    auto path = folder + '/' + std::string(id);
    if (access(path.c_str(), F_OK) == 0) {
        return path;
    }
    for (auto dash = id.find('-'); dash != std::string_view::npos && depth < most_depth;
         dash = id.find('-', dash + 1)) {
        const auto inner = folder + '/' + std::string(id.substr(0, dash));
        if (dash > 0 && is_folder(inner)) {
            if (path = find_file(inner, id.substr(dash + 1), depth + 1); !path.empty()) {
                return path;
            }
        }
    }
    return {};
}

std::optional<Apps::Found> Apps::find_entry(std::string_view id) const {
    if (id.empty() || id.size() > 255 || id.contains('/') || id.contains('\0')) {
        return std::nullopt;
    }
    std::string name(id);
    if (!name.ends_with(".desktop")) {
        name += ".desktop";
    }
    for (const auto &folder : options_.folders) {
        if (auto path = find_file(folder, name, 0); !path.empty()) {
            auto found = read_entry(std::move(name), std::move(path));
            // An app that is marked as deleted hides those in later folders.
            return found && !found->entry.hidden ? std::move(found) : std::nullopt;
        }
    }
    return std::nullopt;
}

std::optional<Apps::Found> Apps::find_window(std::string_view app_id) const {
    std::string small(app_id);
    for (char &c : small) {
        c = c >= 'A' && c <= 'Z' ? static_cast<char>(c + ('a' - 'A')) : c;
    }
    if (small != app_id) {
        if (auto found = find_entry(small)) {
            return found;
        }
    }
    // Some windows have another name, which is in the file.
    for (const auto &folder : options_.folders) {
        for (const auto &name : names_in(folder)) {
            if (!name.ends_with(".desktop")) {
                continue;
            }
            auto found = read_entry(name, folder + '/' + name);
            if (found && !found->entry.hidden && found->entry.window_class == app_id) {
                return found;
            }
        }
    }
    return std::nullopt;
}

std::optional<App> Apps::find(std::string_view id) const {
    auto found = find_entry(id);
    if (!found && !id.empty() && !id.ends_with(".desktop")) {
        found = find_window(id);
    }
    return found ? std::optional(describe(found->id, found->entry)) : std::nullopt;
}

Result<std::vector<std::string>> Apps::terminal() const {
    if (!options_.terminal.empty()) {
        return options_.terminal;
    }
    const std::vector<std::vector<std::string>> known = {
        {"xdg-terminal-exec"},
        {variable("TERMINAL"), "-e"},
        {"foot"},
        {"kitty"},
        {"alacritty", "-e"},
        {"ghostty", "-e"},
        {"wezterm", "start", "--"},
        {"konsole", "-e"},
        {"gnome-terminal", "--"},
        {"xfce4-terminal", "-x"},
        {"xterm", "-e"},
    };
    for (const auto &terminal : known) {
        if (!terminal[0].empty() && has_program(terminal[0])) {
            return terminal;
        }
    }
    return failure("It needs a terminal, and none was found. Set the TERMINAL variable to yours");
}

Result<void> Apps::launch(std::string_view id, const LaunchOptions &how) {
    const auto found = find_entry(id);
    if (!found) {
        return failure("There is no app called " + std::string(id), ENOENT);
    }
    const auto &entry = found->entry;
    const auto fail = [&](const Error &error) {
        return failure("Could not start " + (entry.name.empty() ? found->id : entry.name) + ": " +
                           error.message,
                       error.code);
    };
    auto exec = std::string_view(entry.exec);
    if (!how.action.empty()) {
        const auto action = std::ranges::find(entry.actions, how.action, &DesktopEntry::Action::id);
        if (action == entry.actions.end()) {
            return fail({"It has no action called " + how.action, ENOENT});
        }
        exec = action->exec;
    }
    auto commands = expand_exec(exec, entry, found->path, how.targets);
    if (!commands) {
        return fail(commands.error());
    }
    for (auto &arguments : *commands) {
        if (entry.terminal) {
            auto terminal = this->terminal();
            if (!terminal) {
                return fail(terminal.error());
            }
            arguments.insert(arguments.begin(), terminal->begin(), terminal->end());
        }
        Command command{.arguments = std::move(arguments),
                        .folder = entry.folder.empty() ? home() : entry.folder,
                        .environment = {}};
        if (!how.token.empty()) {
            command.environment = {{"XDG_ACTIVATION_TOKEN", how.token},
                                   {"DESKTOP_STARTUP_ID", how.token}};
        }
        if (auto started = commands_.launch(command); !started) {
            return fail(started.error());
        }
    }
    remember(found->id);
    return {};
}

double Apps::Uses::now(std::int64_t time_now) const noexcept {
    // The clock may have been wrong when it was written.
    const auto age = static_cast<double>(std::max<std::int64_t>(time_now - time, 0));
    return score * std::exp2(-age / half_life);
}

void Apps::load_history() {
    if (history_) {
        return;
    }
    history_.emplace();
    const auto text = read_file(options_.history, limits::settings);
    if (!text) {
        return;
    }
    const std::unique_ptr<yyjson_doc, decltype([](yyjson_doc *doc) { yyjson_doc_free(doc); })>
        document(yyjson_read(text->data(), text->size(), 0));
    std::size_t index = 0, count = 0;
    yyjson_val *key = nullptr, *value = nullptr;
    yyjson_obj_foreach(yyjson_doc_get_root(document.get()), index, count, key, value) {
        const Uses uses{yyjson_get_num(yyjson_obj_get(value, "score")),
                        yyjson_get_sint(yyjson_obj_get(value, "time"))};
        if (std::isfinite(uses.score) && uses.score > 0 && history_->size() < most_remembered) {
            history_->emplace(std::string(yyjson_get_str(key), yyjson_get_len(key)), uses);
        }
    }
}

void Apps::remember(const std::string &id) {
    load_history();
    const auto time = today();
    auto &uses = (*history_)[id];
    uses = {uses.now(time) + 1, time};
    if (history_->size() > most_remembered) {
        history_->erase(std::ranges::min_element(
            *history_, {}, [&](const auto &item) { return item.second.now(time); }));
    }
    const std::unique_ptr<yyjson_mut_doc,
                          decltype([](yyjson_mut_doc *doc) { yyjson_mut_doc_free(doc); })>
        document(yyjson_mut_doc_new(nullptr));
    auto *root = yyjson_mut_obj(document.get());
    yyjson_mut_doc_set_root(document.get(), root);
    for (const auto &[name, item] : *history_) {
        auto *value = yyjson_mut_obj_add_obj(document.get(), root, name.c_str());
        yyjson_mut_obj_add_real(document.get(), value, "score", item.score);
        yyjson_mut_obj_add_int(document.get(), value, "time", item.time);
    }
    std::size_t size = 0;
    const std::unique_ptr<char, decltype([](char *data) { std::free(data); })> text(
        yyjson_mut_write(document.get(), YYJSON_WRITE_PRETTY_TWO_SPACES, &size));
    if (text) {
        ++writing_;
        writer_.write(options_.history, std::string(text.get(), size), [this](Result<void> result) {
            --writing_;
            if (!result && on_problem) {
                on_problem(result.error());
            }
            drop_history();
        });
    }
    if (running_) {
        sort();
        changed(apps_field);
    }
}

// Kept as long as the list is in use or the file is behind.
void Apps::drop_history() {
    if (!running_ && writing_ == 0) {
        history_.reset();
    }
}

} // namespace minnow
