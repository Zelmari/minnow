#pragma once

#include "base/files.hpp"
#include "base/process.hpp"
#include "base/reactive.hpp"
#include "service/app_scope.hpp"
#include "service/desktop_entry.hpp"

#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <span>
#include <string>
#include <string_view>
#include <sys/types.h>
#include <utility>
#include <vector>

namespace minnow {

struct AppAction {
    std::string id;
    std::string name;
    std::string icon;
};

struct App {
    // The name of its file, such as "org.mozilla.firefox.desktop".
    std::string id;
    std::string name;
    // What it is, such as "Web Browser", or a comment.
    std::string description;
    // The name of an icon or the path of a picture.
    std::string icon;
    // More that it can do from a menu, such as "New Private Window".
    std::vector<AppAction> actions;
};

struct LaunchOptions {
    std::string action{};
    // Paths or URLs to open.
    std::vector<std::string> targets{};
    // Lets the new window take the focus.
    std::string token{};
};

// Installed apps: a list to search in, which exists only while someone reads
// it, and a way to start them. Apps that are started often and lately come
// first, which is remembered in a file.
class Apps final : public Service {
  public:
    struct Options {
        // The "applications" folders. An app in an earlier one wins.
        std::vector<std::string> folders;
        // Where to remember which apps were started.
        std::string history;
        std::vector<std::string> languages;
        std::vector<std::string> desktops;
        // A program and its options for apps that need a terminal. The app and
        // its arguments follow. If it is empty, Minnow looks for one.
        std::vector<std::string> terminal;
        static Options from_environment();
    };

    Apps(Loop &loop, Commands &commands, Options options = Options::from_environment());
    ~Apps() override;

    enum : Field { apps_field };
    // Those meant for menus, the most used first and then by name.
    const std::vector<App> &all();
    // Those that fit what was typed, the best one first. The pointers are good
    // until the loop runs again.
    std::vector<const App *> search(std::string_view typed, std::size_t most = 100);

    // Any app, also if it is not meant for menus. The id is one of an app or a
    // window. This reads a file and nothing notices when it changes.
    std::optional<App> find(std::string_view id) const;

    // The app keeps running when Minnow ends.
    Result<void> launch(std::string_view id, const LaunchOptions &how = {});

    // Hears when the history could not be saved.
    std::function<void(const Error &)> on_problem;

  private:
    struct Found {
        std::string id;
        std::string path;
        DesktopEntry entry;
    };
    struct Uses {
        double score = 0; // halves every two weeks
        std::int64_t time = 0;
        double now(std::int64_t time_now) const noexcept;
    };
    struct Seen {
        std::vector<std::string> ids; // in order
        // Links can lead to the same folder again, even from inside of it.
        std::set<std::pair<dev_t, ino_t>> folders;
    };
    struct Item {
        std::size_t app = 0;
        double uses = 0;
        std::string name;
        std::string other;
    };

    void start() override;
    void stop() noexcept override;
    void scan();
    void scan_folder(const std::string &folder, const std::string &prefix, int depth, Seen &seen);
    void add(const std::string &id, const DesktopEntry &entry);
    void sort();
    std::optional<Found> find_entry(std::string_view id) const;
    std::optional<Found> read_entry(std::string id, std::string path) const;
    std::string find_file(const std::string &folder, std::string_view id, int depth) const;
    std::optional<Found> find_window(std::string_view app_id) const;
    Result<std::vector<std::string>> terminal() const;
    void load_history();
    void remember(const std::string &id);
    void drop_history();

    Loop &loop_;
    Commands &commands_;
    Options options_;
    AppScopes scopes_;
    FileWatcher watcher_;
    FileWriter writer_;
    std::vector<FileWatcher::Watch> watches_;
    std::vector<App> apps_;
    std::vector<Item> items_;
    std::optional<std::map<std::string, Uses, std::less<>>> history_;
    int writing_ = 0;
    bool running_ = false;
};

} // namespace minnow
