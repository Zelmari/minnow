#pragma once

#include "base/errand.hpp"
#include "base/limits.hpp"
#include "base/loop.hpp"

#include <functional>
#include <list>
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

// The same for the shell, which must not wait for a drive that may be gone. Then
// it fails with ETIMEDOUT.
Result<std::string> read_file_in_time(const std::string &path, std::size_t limit = limits::file);

// Replaces a file in one step: after a crash or on a full disk there is still
// the old file or the new one, never half of it. Links to the file and its
// permissions stay. Missing folders are created. What programs left in the
// folder that were killed in the middle of this is removed. This waits for the
// disk; in the shell use FileWriter.
Result<void> write_file(const std::string &path, std::string_view text);

// Gets the text of a file, or why it cannot be read, and returns the new one.
using FileChange = std::function<Result<std::string>(Result<std::string> old)>;

// Changes a file that other programs may change in the same moment, such as a
// second Minnow. A lock on PATH.lock lets one in after the other, so nobody
// writes over what somebody else has just saved. The lock file stays, because
// removing it would let two in. Fails if others keep it locked for too long.
Result<void> update_file(const std::string &path, const FileChange &change,
                         std::size_t limit = limits::file,
                         Loop::Duration patience = std::chrono::seconds(5));

// Whether a FileWriter still writes this file, maybe one of an earlier Minnow that
// has ended. This never waits for a drive. It also says so if it cannot know, because
// the kernel does not remember which file somebody writes; wait_for_writers() finds out.
bool still_written(const std::string &path);
// Waits until that is over. For use in an errand.
void wait_for_writers(const std::string &path);

// Writes files the same way without holding up the loop, one after another. A
// process does the waiting and ends when the file is written. One that takes
// long, such as on a dead network drive, does not hold up other files. Several
// writes to one file always happen in their order, also after a new start of
// Minnow and under different names. Only if a link on a network drive leads to the
// file and that drive does not answer within half a second, nobody can know that in
// time. Those to different files may overtake each other after a second.
class FileWriter {
  public:
    using Done = std::function<void(Result<void>)>;

    explicit FileWriter(Loop &loop);
    // Waits 1.5 seconds at most until everything is written. Whatever takes longer is
    // written later, even if Minnow is gone by then.
    ~FileWriter();
    FileWriter(const FileWriter &) = delete;
    FileWriter &operator=(const FileWriter &) = delete;

    // A newer text for a file that is still waiting replaces the older one, and
    // both callbacks get the result of the newer one. After 30 seconds without an
    // answer from the drive they get an error, but the file is still written
    // if the drive comes back.
    void write(std::string path, std::string text, Done done = {});
    // Calls update_file(). The change runs in the other process, so nothing that
    // it does to the memory of the shell has an effect. Here, too, a newer one
    // replaces one that waits.
    void update(std::string path, FileChange change, std::size_t limit, Done done = {});

    // Until callbacks hear that a drive does not answer.
    static inline Loop::Duration give_up_after = std::chrono::seconds(30);

  private:
    struct Job;
    void add(std::string path, std::function<Result<void>(const std::string &path)> work,
             Done done);
    void start_next();
    void start(Job &job);
    void late(Job &job);
    void finished(Job &job, Result<void> result);
    Loop &loop_;
    std::list<Job> jobs_;
    bool ending_ = false;
};

// Tells when files or folders change. It follows links, notices files that are
// replaced instead of written, and waits for files and folders that do not
// exist yet. All watches share one inotify descriptor, which exists only while
// something is watched. A path on a network drive is watched as soon as the
// drive answers; changes from other computers go unnoticed.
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
    // written. Folders inside it need their own watch. Both also call back once
    // if watching began only after they returned, because the drive was slow.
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
    void use(int id);
    void release(int id);
    bool asking() const;
    void remove_unused();
    void close_if_unused();
    Loop &loop_;
    Fd fd_;
    Loop::Watch loop_watch_;
    std::vector<std::shared_ptr<Watch::Entry>> entries_;
    std::vector<Node> nodes_;
    // Something happened that no path knew about yet.
    bool missed_ = false;
};

} // namespace minnow
