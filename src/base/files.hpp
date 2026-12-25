#pragma once

#include "base/limits.hpp"
#include "base/loop.hpp"

#include <functional>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

namespace minnow {

// The full path of what a person wrote: "~/notes" is in the home folder. Fails
// if it begins with neither / nor ~/, because Minnow has no folder to start from.
Result<std::string> full_path(std::string_view path);

// Reads a whole file, also from /proc and /sys. Refuses files over the limit
// and everything that is not a plain file, because a pipe could wait forever.
Result<std::string> read_file(const std::string &path, std::size_t limit = limits::file);

// Replaces a file in one step: after a crash or on a full disk there is still
// the old file or the new one, never half of it. Links to the file and its
// permissions stay. Missing folders are created. This waits for the disk; in
// the shell use FileWriter.
Result<void> write_file(const std::string &path, std::string_view text);

// Writes files the same way without holding up the loop, one after another. A
// thread does the waiting and ends when nothing is left to write.
class FileWriter {
  public:
    using Done = std::function<void(Result<void>)>;

    explicit FileWriter(Loop &loop);
    // Waits until everything is written.
    ~FileWriter();
    FileWriter(const FileWriter &) = delete;
    FileWriter &operator=(const FileWriter &) = delete;

    // A newer text for a file that is still waiting replaces the older one, and
    // both callbacks get the result of the newer one.
    void write(std::string path, std::string text, Done done = {});

  private:
    struct Job;
    struct State;
    void start_next();
    void finished();
    Loop &loop_;
    std::unique_ptr<State> state_;
};

// Tells when files or folders change. It follows links, notices files that are
// replaced instead of written, and waits for files and folders that do not
// exist yet. All watches share one inotify descriptor, which exists only while
// something is watched.
class FileWatcher {
  public:
    class Watch {
      public:
        Watch() noexcept = default;
        Watch(Watch &&) noexcept = default;
        Watch &operator=(Watch &&other) noexcept;
        ~Watch();
        explicit operator bool() const noexcept { return entry_ != nullptr; }

      private:
        friend FileWatcher;
        struct Entry;
        explicit Watch(std::shared_ptr<Entry> entry) noexcept : entry_(std::move(entry)) {}
        std::shared_ptr<Entry> entry_;
    };

    explicit FileWatcher(Loop &loop);
    ~FileWatcher();
    FileWatcher(const FileWatcher &) = delete;
    FileWatcher &operator=(const FileWatcher &) = delete;

    // Calls back when the file has other content or another file has its name,
    // and when it appears or disappears. Changes in quick succession count as
    // one: the callback waits until nothing happened for the settling time, but
    // at most ten times as long.
    Result<Watch> file(std::string path, std::function<void()> changed,
                       Loop::Duration settle = default_settle);
    // The same for a folder: when something in it is added, removed, renamed or
    // written. Folders inside it need their own watch.
    Result<Watch> folder(std::string path, std::function<void()> changed,
                         Loop::Duration settle = default_settle);

    static constexpr Loop::Duration default_settle = std::chrono::milliseconds(100);

  private:
    friend Watch;
    struct Node;
    Result<Watch> add(std::string path, bool folder, std::function<void()> changed,
                      Loop::Duration settle);
    Result<void> open();
    void ready();
    void close_if_unused();
    Loop &loop_;
    Fd fd_;
    Loop::Watch loop_watch_;
    std::vector<std::shared_ptr<Watch::Entry>> entries_;
    std::vector<Node> nodes_;
};

} // namespace minnow
