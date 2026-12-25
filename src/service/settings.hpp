#pragma once

#include "base/files.hpp"
#include "base/reactive.hpp"

#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace minnow {

// Values a config wants to keep, such as the chosen theme. They live in one
// JSON file that people may edit. It is read when a value is first needed,
// written a second after a change and at the end.
//
// Values are JSON text, for example `"dark"` or `[1,2]`. Changes to the file
// show up at once. If the file and Minnow change at the same time, only the
// values that Minnow changed are written over.
class Settings : public Source {
  public:
    // The writer and the watcher must outlive this.
    Settings(Loop &loop, FileWriter &writer, FileWatcher &watcher, std::string path);
    // Hands unsaved values to the writer.
    ~Settings() override;

    // Valid until the next change.
    std::optional<std::string_view> get(std::string_view name);
    // Fails if the value is not JSON, or if everything together gets too large.
    Result<void> set(std::string_view name, std::string_view json);
    void remove(std::string_view name);
    std::vector<std::string> names();

    // Hears about a file that cannot be read or written. A file with a mistake
    // is never lost: the values in it are ignored, and before Minnow writes the
    // file it keeps a copy that ends in ".broken".
    std::function<void(const Error &)> on_problem;

  private:
    struct Entry {
        std::string name;
        std::string json;      // empty: removed, but the file does not know yet
        std::uint32_t unsaved; // number of the change, or 0
    };
    static Field field(std::string_view name) noexcept;
    Entry *find(std::string_view name) noexcept;
    void load();
    void put(Entry &entry, std::string json);
    Result<void> merge(std::string_view text);
    void read_again();
    void save();
    void saved(std::uint32_t change, const Result<void> &result);
    Result<void> keep_copy(std::string_view text) const;
    std::string text() const;
    void report(const Error &error) const;

    static constexpr Field names_field = 0x7fffffff;
    FileWriter &writer_;
    FileWatcher &watcher_;
    FileWatcher::Watch watch_;
    Loop::Timer timer_;
    std::string path_;
    std::vector<Entry> entries_;
    std::uint32_t last_change_ = 0;
    std::shared_ptr<Settings *> self_; // lets the writer notice that this is gone
    bool loaded_ = false;
};

} // namespace minnow
