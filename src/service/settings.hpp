#pragma once

#include "base/errand.hpp"
#include "base/files.hpp"
#include "base/reactive.hpp"

#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace minnow {

// Values a config wants to keep, such as the chosen theme. They live in one
// JSON file that people may edit. It is read when a value is first needed,
// written a second after a change and at the end.
//
// Values are JSON text, for example `"dark"` or `[1,2]`. Changes to the file
// show up at once. If somebody else changes the file at the same time, only the
// values that were changed here are written over.
//
// If its drive does not answer, get() has nothing to tell, and whoever gets
// nothing may take a default, change it and save that. So from then on, nothing
// can be changed until the file has been read and the config has started again
// with what is in it. That is not needed if nothing it asked for is there.
class Settings : public Source {
  public:
    // The writer and the watcher must outlive this.
    Settings(Loop &loop, FileWriter &writer, FileWatcher &watcher, std::string path);
    // Hands unsaved values to the writer.
    ~Settings() override;

    // Valid until the next change. Outside of an effect it waits for the drive, for
    // as long as Errand::ask() does.
    std::optional<std::string_view> get(std::string_view name);
    // Fails if the value is not JSON, if everything together gets too large, or if
    // the caller may not know what is in the file.
    Result<void> set(std::string_view name, std::string_view json);
    Result<void> remove(std::string_view name);
    std::vector<std::string> names();

    // Hears about a file that cannot be read or written. A file with a mistake
    // is never lost: the values in it are ignored, and before Minnow writes the
    // file it keeps a copy that ends in ".broken". A file without any text says
    // nothing about the values, because editors and full disks leave one behind.
    // Only a file that is gone means that all values are.
    std::function<void(const Error &)> on_problem;

    // The file was read after somebody had asked in vain for something in it. The
    // config has to start again.
    std::function<void()> on_late;
    // What somebody asked for in vain.
    struct Missed {
        std::vector<std::string> names{};
        bool all = false;
        // It was there after all.
        bool wrong = false;
    };
    // A new config has not asked for anything yet. If the old one stays, give it
    // back what this returned.
    Missed start_again() {
        refused_ = false;
        return std::exchange(missed_, {});
    }
    void go_on(Missed missed);
    // The new config has mistakes. If one of them is that it could not save anything,
    // on_late follows as soon as the file has been read, whatever is in it.
    void failed_to_start();

  private:
    struct Entry {
        std::string name;
        std::string json;      // empty: removed, but the file does not know yet
        std::uint32_t unsaved; // number of the change, or 0
    };
    using Entries = std::vector<Entry>;
    static Field field(std::string_view name) noexcept;
    static Result<Entries> entries_in(const std::string &path, std::string_view text);
    static void add_unsaved(Entries &file, const Entries &ours);
    static Result<std::string> new_text(const std::string &path, const Entries &ours,
                                        Result<std::string> old);
    Entry *find(std::string_view name) noexcept;
    // now: the caller needs the file at once.
    void load(bool now);
    // Tries again if the file could not be read, unless an effect asks.
    void load_now();
    Result<void> may_change();
    void compare(const Missed &missed);
    void put(Entry &entry, std::string json);
    void take(Entries file);
    void forget_saved(const Entries &file);
    void take_text(const Result<std::string> &text);
    void save();
    void saved(std::uint32_t change, const Result<void> &result);
    void report(const Error &error) const;

    static constexpr Field names_field = 0x7fffffff;
    FileWriter &writer_;
    FileWatcher &watcher_;
    FileWatcher::Watch watch_;
    Loop::Timer timer_;
    std::string path_;
    std::vector<Entry> entries_;
    std::uint32_t last_change_ = 0;
    // Up to this change, the drive took so long that nobody told when it was written.
    std::uint32_t given_up_ = 0;
    std::shared_ptr<Settings *> self_; // lets the writer notice that this is gone
    Inquiry inquiry_;
    Missed missed_;
    // Why the file could not be read so far, if a drive has answered.
    std::string unread_;
    // The text whose mistake was reported last, as a hash. It may be read several times.
    std::size_t reported_ = 0;
    bool loaded_ = false;
    // Whether it is known what the file says.
    bool read_ = false;
    bool waited_ = false;
    bool refused_ = false; // to change something
    bool restart_ = false; // once the file has been read
};

} // namespace minnow
