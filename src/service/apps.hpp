#pragma once

#include "base/errand.hpp"
#include "base/files.hpp"
#include "base/process.hpp"
#include "base/reactive.hpp"
#include "service/app_scope.hpp"
#include "service/desktop_entry.hpp"

#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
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
//
// Folders on a drive that does not answer hold up nothing. Their apps join the
// list as soon as the drive does. The same goes for apps that need a program there.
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
    // window. This reads a file and nothing notices when it changes. Folders
    // whose drive does not answer are skipped.
    std::optional<App> find(std::string_view id) const;

    // The app keeps running when Minnow ends.
    Result<void> launch(std::string_view id, const LaunchOptions &how = {});

    // Hears when the history could not be saved.
    std::function<void(const Error &)> on_problem;

  private:
    struct Installed {
        std::string id;
        std::string path;
        DesktopEntry entry;
    };
    struct Uses {
        double score = 0; // halves every two weeks
        std::int64_t time = 0;
        double now(std::int64_t time_now) const noexcept;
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
    // Makes the list out of all listings. Returns whether there are folders
    // inside that nobody watched before.
    bool merge();
    bool watch(const std::string &folder);
    void find_programs();
    void forget_listings();
    void sort();
    Result<Installed> find_entry(std::string_view id) const;
    std::optional<Installed> find_window(std::string_view app_id) const;
    // Nothing if the app is marked as deleted.
    std::optional<Installed> unpack_entry(const std::string &found) const;
    Result<std::vector<std::string>> terminal() const;
    // One of the "applications" folders, while there is a list.
    struct Folder {
        std::unique_ptr<Inquiry> inquiry;
        std::string listing;
    };

    // Fails if the drive with the history does not answer.
    Result<void> load_history();
    Result<void> take_history(const Result<std::string> &text);
    void remember(const std::string &id);
    void drop_history();

    Loop &loop_;
    Commands &commands_;
    Options options_;
    AppScopes scopes_;
    FileWatcher watcher_;
    FileWriter writer_;
    std::map<std::string, FileWatcher::Watch, std::less<>> watches_;
    std::vector<Folder> folders_;
    // Programs that apps need, if the kernel alone does not know whether they are
    // there. Until that is found out, it is false.
    std::map<std::string, bool, std::less<>> programs_;
    Errand look_for_programs_;
    std::size_t looked_for_ = 0;
    // Those on drives that do not answer. The errand waits for them after all others.
    std::vector<std::string> late_programs_;
    bool waiting_for_programs_ = false;
    std::vector<App> apps_;
    std::vector<Item> items_;
    std::optional<std::map<std::string, Uses, std::less<>>> history_;
    std::unique_ptr<Inquiry> history_inquiry_;
    int writing_ = 0;
    bool running_ = false;
    bool scanning_ = false;
    bool near_ = false; // no listing has needed another process
};

} // namespace minnow
