#include "service/apps.hpp"

#include "base/pack.hpp"
#include "service/app_search.hpp"

#include <algorithm>
#include <array>
#include <cerrno>
#include <cmath>
#include <cstdlib>
#include <ctime>
#include <dirent.h>
#include <malloc.h>
#include <set>
#include <sys/stat.h>
#include <unistd.h>
#include <utility>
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

enum class Answer : std::uint8_t { no, yes, unknown };

// Where a program can be. Any of them will do.
std::vector<std::string> places_of(const std::string &name) {
    if (name.contains('/')) {
        return {name};
    }
    auto places = split(variable("PATH"), ':');
    for (auto &place : places) {
        place += '/' + name;
    }
    return places;
}

// Whether there is such a program, as far as that is known without waiting.
Answer has_program(const std::string &name) {
    auto answer = Answer::no;
    for (const auto &path : places_of(name)) {
        const auto where = reach(path);
        if (where == Reach::ready && find_program(path)) {
            return Answer::yes;
        }
        if (where == Reach::away) {
            answer = Answer::unknown;
        }
    }
    return answer;
}

// The same, but this waits for as long as the drives need.
bool wait_for_program(const std::string &name) {
    return std::ranges::any_of(places_of(name), [](const std::string &path) {
        struct stat info{};
        return stat(path.c_str(), &info) == 0 && S_ISREG(info.st_mode) &&
               access(path.c_str(), X_OK) == 0;
    });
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

std::optional<DesktopEntry> parse(const Result<std::string> &text, const Apps::Options &options) {
    return text ? DesktopEntry::parse(*text, options.languages, options.desktops) : std::nullopt;
}

// What a folder has is packed, because another process may have to look. Each
// part starts with one of these letters and a name.
// After uncertain_part comes a program without which the app is hidden.
constexpr char folder_part = 'f', app_part = 'a', uncertain_part = 'u', hidden_part = 'h';

void pack_app(Packer &into, const DesktopEntry &entry) {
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
    const auto app = describe("", entry);
    into.add(app.name).add(app.description).add(app.icon);
    into.add(static_cast<std::uint32_t>(app.actions.size()));
    for (const auto &action : app.actions) {
        into.add(action.id).add(action.name).add(action.icon);
    }
    into.add(plain_letters(entry.name)).add(plain);
}

App unpack_app(Unpacker &from, std::string &plain_name, std::string &other) {
    App app;
    app.name = from.text();
    app.description = from.text();
    app.icon = from.text();
    app.actions.resize(from.number<std::uint32_t>());
    for (auto &action : app.actions) {
        action.id = from.text();
        action.name = from.text();
        action.icon = from.text();
    }
    plain_name = from.text();
    other = from.text();
    return app;
}

// Lists the apps of a folder and of those inside of it.
class Listing {
  public:
    explicit Listing(const Apps::Options &options) : options_(options) {}

    Found of(const std::string &folder) {
        add(folder, "", 0);
        return away_ ? Found(std::unexpected(std::move(*away_))) : Found(packed_.take());
    }

  private:
    bool may_use(const std::string &path) {
        if (!reachable(path)) {
            away_ = Away{path};
        }
        return !away_;
    }

    void add(const std::string &folder, const std::string &prefix, int depth) {
        struct stat info{};
        if (!may_use(folder) || stat(folder.c_str(), &info) != 0 ||
            !seen_.emplace(info.st_dev, info.st_ino).second) {
            return;
        }
        if (depth > 0) {
            packed_.add(folder_part).add(folder);
        }
        for (const auto &name : names_in(folder)) {
            const auto path = folder + '/' + name;
            if (!may_use(path)) {
                return;
            }
            const auto id = prefix + name;
            if (name.ends_with(".desktop")) {
                add_app(id, path);
            } else if (depth < most_depth && is_folder(path)) {
                add(path, id + '-', depth + 1);
            }
            if (away_ || count_ > most_apps) {
                return;
            }
        }
    }

    void add_app(const std::string &id, const std::string &path) {
        ++count_;
        const auto entry = parse(read_file(path, largest_entry), options_);
        const bool shown = entry && !entry->hidden && !entry->no_display;
        const auto works = !shown                    ? Answer::no
                           : entry->try_exec.empty() ? Answer::yes
                                                     : has_program(entry->try_exec);
        packed_.add(works == Answer::yes  ? app_part
                    : works == Answer::no ? hidden_part
                                          : uncertain_part);
        packed_.add(id);
        if (works == Answer::unknown) {
            packed_.add(entry->try_exec);
        }
        if (works != Answer::no) {
            pack_app(packed_, *entry);
        }
    }

    const Apps::Options &options_;
    Packer packed_;
    // Links can lead to the same folder again, even from inside of it.
    std::set<std::pair<dev_t, ino_t>> seen_;
    std::size_t count_ = 0;
    std::optional<Away> away_;
};

// "kde-konsole.desktop" can also be "kde/konsole.desktop". Empty if there is none.
Found find_file(const std::string &folder, std::string_view id, int depth) {
    auto path = folder + '/' + std::string(id);
    if (!reachable(path)) {
        return std::unexpected(Away{path});
    }
    if (access(path.c_str(), F_OK) == 0) {
        return path;
    }
    for (auto dash = id.find('-'); dash != std::string_view::npos && depth < most_depth;
         dash = id.find('-', dash + 1)) {
        const auto inner = folder + '/' + std::string(id.substr(0, dash));
        if (!reachable(inner)) {
            return std::unexpected(Away{inner});
        }
        if (dash > 0 && is_folder(inner)) {
            if (auto found = find_file(inner, id.substr(dash + 1), depth + 1);
                !found || !found->empty()) {
                return found;
            }
        }
    }
    return "";
}

std::string pack_file(const std::string &id, const std::string &path) {
    return Packer().add(id).add(path).add(pack(read_file(path, largest_entry))).take();
}

// The file that belongs to windows with this name, or nothing.
Found find_class(const std::string &folder, std::string_view window_class,
                 const Apps::Options &options) {
    if (!reachable(folder)) {
        return std::unexpected(Away{folder});
    }
    for (const auto &name : names_in(folder)) {
        if (!name.ends_with(".desktop")) {
            continue;
        }
        const auto path = folder + '/' + name;
        if (!reachable(path)) {
            return std::unexpected(Away{path});
        }
        const auto entry = parse(read_file(path, largest_entry), options);
        if (entry && !entry->hidden && entry->window_class == window_class) {
            return pack_file(name, path);
        }
    }
    return "";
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
    : loop_(loop), commands_(commands), options_(std::move(options)), scopes_(loop), watcher_(loop),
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
    scanning_ = true; // until scan() has made the list
    if (!history_) {
        // Until it is there, the order is by name.
        history_inquiry_ = std::make_unique<Inquiry>(
            loop_, options_.history,
            [this]() -> Found { return pack(read_file(options_.history, limits::settings)); },
            [this](const std::string &found) {
                if (!history_ && take_history(unpack_result(found)) && !scanning_) {
                    sort();
                    changed(apps_field);
                }
            });
        history_inquiry_->look();
    }
    for (const auto &path : options_.folders) {
        // Watch first, so that nothing is missed in between.
        watch(path);
        auto &folder = folders_.emplace_back();
        folder.inquiry = std::make_unique<Inquiry>(
            loop_, path, [this, path] { return Listing(options_).of(path); },
            [this, index = folders_.size() - 1](std::string found) {
                folders_[index].listing = std::move(found);
                if (scanning_) {
                    return;
                }
                if (merge()) {
                    scan();
                }
                changed(apps_field);
            });
    }
    scan();
}

void Apps::stop() noexcept {
    running_ = false;
    folders_.clear();
    history_inquiry_.reset();
    programs_.clear();
    late_programs_.clear();
    look_for_programs_ = {};
    watches_.clear();
    apps_ = std::vector<App>();
    items_ = std::vector<Item>();
    drop_history();
    // The list was in many small pieces, which the allocator would keep.
    malloc_trim(0);
}

void Apps::scan() {
    look_for_programs_ = {};
    programs_.clear();
    late_programs_.clear();
    looked_for_ = 0;
    scanning_ = true;
    bool again = true;
    // A second time if something may have happened before it was watched.
    for (int round = 0; again && round < 2; ++round) {
        near_ = true;
        for (auto &folder : folders_) {
            near_ = folder.inquiry->look() && near_;
        }
        again = merge();
    }
    if (look_for_programs_.running()) {
        look_for_programs_.wait();
        merge();
    }
    scanning_ = false;
    forget_listings();
}

// The next look at them is as quick as this one.
void Apps::forget_listings() {
    if (near_ && !look_for_programs_.running()) {
        for (auto &folder : folders_) {
            folder.listing = {};
        }
    }
}

bool Apps::merge() {
    apps_.clear();
    items_.clear();
    bool found_folders = false;
    std::vector<std::string> ids; // in order
    for (const auto &folder : folders_) {
        for (Unpacker from(folder.listing); !from.empty();) {
            const auto part = from.number<char>();
            auto id = from.text();
            if (part == folder_part) {
                found_folders = watch(id) || found_folders;
                continue;
            }
            bool shown = part == app_part;
            if (part == uncertain_part) {
                shown = programs_.try_emplace(from.text(), false).first->second;
            }
            Item item;
            App app;
            if (part != hidden_part) {
                app = unpack_app(from, item.name, item.other);
            }
            const auto place = std::ranges::lower_bound(ids, id);
            if (ids.size() >= most_apps || (place != ids.end() && *place == id)) {
                continue;
            }
            ids.insert(place, id);
            if (shown) {
                app.id = std::move(id);
                item.app = apps_.size();
                items_.push_back(std::move(item));
                apps_.push_back(std::move(app));
            }
        }
    }
    sort();
    find_programs();
    return found_folders;
}

// The list is shown without the apps that are not certain, and they join it later.
void Apps::find_programs() {
    const bool more = programs_.size() != looked_for_;
    if (look_for_programs_.running() && !(more && waiting_for_programs_)) {
        return;
    }
    std::vector<std::string> names;
    if (more) {
        for (const auto &[name, found] : programs_) {
            names.push_back(name);
        }
        looked_for_ = names.size();
        late_programs_.clear();
    } else {
        names = std::exchange(late_programs_, {});
    }
    if (names.empty()) {
        return;
    }
    // At first, no drive holds up the answers about others.
    const bool wait = waiting_for_programs_ = !more;
    auto path = names.front();
    for (const auto &place : places_of(path)) {
        if (reach(place) == Reach::away) {
            path = place;
        }
    }
    look_for_programs_ =
        Errand(loop_, {.path = std::move(path),
                       .work =
                           [names, wait](const Errand::Send &send) {
                               Packer answers;
                               for (const auto &name : names) {
                                   auto answer = Answer::no;
                                   if (wait) {
                                       answer = wait_for_program(name) ? Answer::yes : Answer::no;
                                   } else if (const auto found = find_program(name)) {
                                       answer = Answer::yes;
                                   } else if (found.error().code == ETIMEDOUT) {
                                       answer = Answer::unknown;
                                   }
                                   answers.add(name).add(static_cast<int>(answer));
                               }
                               send(answers.take());
                           },
                       .answer =
                           [this](const std::vector<std::string> &messages) {
                               const std::string found = messages.empty() ? "" : messages.front();
                               for (Unpacker from(found); !from.empty();) {
                                   auto name = from.text();
                                   const auto answer = static_cast<Answer>(from.number<int>());
                                   programs_[name] = answer == Answer::yes;
                                   if (answer == Answer::unknown) {
                                       late_programs_.push_back(std::move(name));
                                   }
                               }
                               if (!scanning_) {
                                   merge();
                                   changed(apps_field);
                                   forget_listings();
                               }
                           }});
}

bool Apps::watch(const std::string &folder) {
    const auto [place, added] = watches_.try_emplace(folder);
    if (added) {
        auto result = watcher_.folder(folder, [this] {
            scan();
            changed(apps_field);
        });
        if (result) {
            place->second = std::move(*result);
        } else if (on_problem) {
            on_problem(result.error());
        }
    }
    return added;
}

void Apps::sort() {
    const auto time = today();
    for (auto &item : items_) {
        if (history_) {
            const auto uses = history_->find(apps_[item.app].id);
            item.uses = uses == history_->end() ? 0 : uses->second.now(time);
        }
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

std::optional<Apps::Installed> Apps::unpack_entry(const std::string &found) const {
    Unpacker from(found);
    Installed app{.id = from.text(), .path = from.text(), .entry = {}};
    auto entry = parse(unpack_result(from.text()), options_);
    if (!entry || entry->hidden) {
        return std::nullopt;
    }
    app.entry = std::move(*entry);
    return app;
}

Result<Apps::Installed> Apps::find_entry(std::string_view id) const {
    const std::string missing = "There is no app called " + std::string(id);
    if (id.empty() || id.size() > 255 || id.contains('/') || id.contains('\0')) {
        return failure(missing, ENOENT);
    }
    std::string name(id);
    if (!name.ends_with(".desktop")) {
        name += ".desktop";
    }
    std::string silent;
    for (const auto &folder : options_.folders) {
        const auto found = Errand::find_out(folder, [&] {
            return find_file(folder, name, 0).transform([&](const std::string &path) {
                return path.empty() ? "" : pack_file(name, path);
            });
        });
        if (!found && found.error().code != ETIMEDOUT) {
            // This disk is only asleep. A later folder may have another version.
            return failure(found.error().message, found.error().code);
        }
        if (!found) {
            silent += ". " + found.error().message;
        } else if (!found->empty()) {
            // An app that is marked as deleted hides those in later folders.
            if (auto app = unpack_entry(*found)) {
                return std::move(*app);
            }
            break;
        }
    }
    return failure(missing + silent, ENOENT);
}

std::optional<Apps::Installed> Apps::find_window(std::string_view app_id) const {
    std::string small(app_id);
    for (char &c : small) {
        c = c >= 'A' && c <= 'Z' ? static_cast<char>(c + ('a' - 'A')) : c;
    }
    if (small != app_id) {
        if (auto found = find_entry(small)) {
            return std::move(*found);
        }
    }
    // Some windows have another name, which is in the file.
    for (const auto &folder : options_.folders) {
        const auto found =
            Errand::find_out(folder, [&] { return find_class(folder, app_id, options_); });
        if (found && !found->empty()) {
            return unpack_entry(*found);
        }
    }
    return std::nullopt;
}

std::optional<App> Apps::find(std::string_view id) const {
    std::optional<Installed> found;
    if (auto entry = find_entry(id)) {
        found = std::move(*entry);
    } else if (!id.empty() && !id.ends_with(".desktop")) {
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
        if (terminal[0].empty()) {
            continue;
        }
        auto answer = has_program(terminal[0]);
        if (answer == Answer::unknown) {
            const auto found = find_program(terminal[0]);
            if (!found && found.error().code != ENOENT && found.error().code != ETIMEDOUT) {
                return std::unexpected(found.error()); // it may well be the one to use
            }
            answer = found ? Answer::yes : Answer::no;
        }
        if (answer == Answer::yes) {
            return terminal;
        }
    }
    return failure("It needs a terminal, and none was found. Set the TERMINAL variable to yours");
}

Result<void> Apps::launch(std::string_view id, const LaunchOptions &how) {
    const auto found = find_entry(id);
    if (!found) {
        return std::unexpected(found.error());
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
        command.add_activation_token(how.token);
        const auto started = commands_.launch(command);
        if (!started) {
            return fail(started.error());
        }
        scopes_.add(*started, std::string_view(found->id).substr(0, found->id.rfind(".desktop")));
    }
    remember(found->id);
    return {};
}

double Apps::Uses::now(std::int64_t time_now) const noexcept {
    // The clock may have been wrong when it was written. In doubles, because the
    // difference of two times from the file may not fit.
    const double age = std::max(static_cast<double>(time_now) - static_cast<double>(time), 0.0);
    return score * std::exp2(-age / half_life);
}

Result<void> Apps::load_history() {
    if (history_) {
        return {};
    }
    return take_history(read_file_in_time(options_.history, limits::settings));
}

Result<void> Apps::take_history(const Result<std::string> &text) {
    if (!text && text.error().code != ENOENT && text.error().code != EFBIG) {
        return std::unexpected(text.error());
    }
    history_.emplace();
    if (!text) {
        return {};
    }
    const std::unique_ptr<yyjson_doc, decltype([](yyjson_doc *doc) { yyjson_doc_free(doc); })>
        document(yyjson_read(text->data(), text->size(), 0));
    // yyjson_obj_foreach does pointer arithmetic on what it gets, even on null.
    yyjson_val *const root = yyjson_doc_get_root(document.get());
    if (!yyjson_is_obj(root)) {
        return {};
    }
    std::size_t index = 0, count = 0;
    yyjson_val *key = nullptr, *value = nullptr;
    yyjson_obj_foreach(root, index, count, key, value) {
        const Uses uses{yyjson_get_num(yyjson_obj_get(value, "score")),
                        yyjson_get_sint(yyjson_obj_get(value, "time"))};
        if (std::isfinite(uses.score) && uses.score > 0 && history_->size() < most_remembered) {
            history_->emplace(std::string(yyjson_get_str(key), yyjson_get_len(key)), uses);
        }
    }
    return {};
}

void Apps::remember(const std::string &id) {
    if (const auto loaded = load_history(); !loaded) {
        // Writing would forget everything that is in the file.
        if (on_problem) {
            on_problem(loaded.error());
        }
        return;
    }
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
