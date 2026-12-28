#pragma once

#include "base/error.hpp"
#include "base/fd.hpp"
#include "base/loop.hpp"

#include <cstdint>
#include <expected>
#include <functional>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

// A network drive that is gone, or a file system whose program hangs, never
// answers. Whoever asks it for a file waits forever, and nothing can wake them.
// So the shell asks only the kernel, and leaves the rest to other processes.
namespace minnow {

enum class Reach : std::uint8_t {
    // On this computer, and the kernel remembers the way. Using it does not wait
    // for another computer or program.
    ready,
    // The kernel knows that there is no such file.
    nothing,
    // Only the drive can tell, which may take forever.
    away,
};

// What the kernel remembers about a path. This never waits. Without follow, it
// is about a link and not about what the link leads to.
Reach reach(const std::string &path, bool follow = true);

// Whether work that can run in both processes may use a path here. An errand may
// use everything, because nobody minds if it waits.
bool reachable(const std::string &path);

// Where a path leads, without links and dots.
struct Destination {
    std::string path;
    // The network drive that it is on or that comes next on the way, if any.
    std::string drive;
    // Whether this is all of the way. Otherwise the kernel does not remember the rest,
    // and another name for the same file may give something else.
    bool certain = false;
};
// What the kernel remembers of that. This never waits.
Destination destination(const std::string &path);

// The first path that was not reachable.
struct Away {
    std::string path;
};
// What such work found. If it is Away, it runs again in an errand.
using Found = std::expected<std::string, Away>;

// How long the shell waits for a drive before it goes on without the answer.
// Tests that count on the answer set more.
inline Loop::Duration drive_patience = std::chrono::milliseconds(100);
// The same if the answer is needed at once and the file is probably on a disk of
// this computer, which can be busy or asleep. Also for all drives while the first
// config loads: nothing is on the screen yet that could freeze, and the config
// may ask only once.
inline Loop::Duration disk_patience = std::chrono::seconds(1);
// For an errand that asks about another drive on its way. Nobody waits for it.
inline Loop::Duration errand_patience = std::chrono::seconds(5);

// Work with files in a process of its own, a copy of this one that ends
// afterwards. It costs about half a millisecond, so look at reach() first.
class Errand {
  public:
    // Sends a message to the shell.
    using Send = std::function<void(std::string_view message)>;
    // Runs in the other process. What it changes in memory is lost.
    using Work = std::function<void(const Send &send)>;
    // Gets all messages once the work has ended, or none if something went wrong.
    // It may destroy the errand.
    using Answer = std::function<void(std::vector<std::string> messages)>;

    struct Options {
        // The file or folder it is about. If its drive is known not to answer,
        // nobody waits for it again.
        std::string path{};
        Work work{};
        Answer answer{};
        // Keeps this descriptor open for the work.
        int keep = -1;
        // For writing: it also ends its work if the errand is destroyed or Minnow
        // ends, and if there can be no other process, Minnow does the work itself.
        bool must_finish = false;
    };

    Errand() noexcept = default;
    // Starts it and returns at once. The answer comes from wait() or the loop.
    Errand(Loop &loop, Options options);
    Errand(Errand &&) noexcept = default;
    Errand &operator=(Errand &&other) noexcept;
    // Ends the process, whatever it is doing, unless it must finish.
    ~Errand();

    bool running() const noexcept;
    // Can be read once its process has ended, also in other errands. Empty if it has
    // none.
    Fd process() const noexcept;
    // Waits for the end, but not after this moment. If the drive is known not to
    // answer, it waits only for work that must finish.
    void wait(Loop::Clock::time_point until) { wait(until, until); }
    // With another limit for a disk of this computer.
    void wait(Loop::Clock::time_point until, Loop::Clock::time_point until_near);
    void wait() { wait(Loop::Clock::now() + drive_patience); }

    // For whoever needs the answer right now: returns what the work returns, or
    // fails with ETIMEDOUT if the drive does not answer in time. For a disk of
    // this computer that is EAGAIN: it is only asleep or busy, so go on without
    // the answer only if that does no harm. An errand can use this too, and only
    // starts another process for drives that have not answered it before. The shell
    // learns of that process, so that not more and more of them wait for a dead drive.
    static Result<std::string> ask(const std::string &path,
                                   const std::function<std::string()> &work);
    // The same, but it does the work here if nobody has to wait for that.
    static Result<std::string> find_out(const std::string &path,
                                        const std::function<Found()> &work);
    // If Minnow is a service of systemd, the end of Minnow is the end of every process
    // in it, and whoever stops or starts it again waits for those that cannot end.
    // This moves all errands that are still at work out of the service. With patience, for
    // the end of Minnow, it does the same with everybody else who was killed but cannot
    // end, and waits that long for systemd. Outside of a service it does nothing.
    static void leave_service(Loop::Duration patience);
    // Whether this is the process of an errand.
    static bool inside() noexcept;

  private:
    struct State;
    std::shared_ptr<State> state_;
};

// Finds something out about a file or folder, as often as somebody asks. For
// values that people see: the shell goes on, and the answer comes when it comes.
class Inquiry {
  public:
    using Work = std::function<Found()>;
    // It may destroy this.
    using Answer = std::function<void(std::string found)>;

    Inquiry(Loop &loop, std::string path, Work work, Answer answer);
    Inquiry(const Inquiry &) = delete;
    Inquiry &operator=(const Inquiry &) = delete;

    // The answer comes before this returns, unless a drive takes too long. If it
    // was looking already, it looks once more after that. Returns whether the
    // work could be done here. needed: as patient as Errand::ask().
    bool look(bool needed = false);
    // Waits for an answer that is still to come, for as long as Errand::ask().
    void wait();
    // Forgets what it was looking for.
    void stop() noexcept;
    // Whether an answer is still to come.
    bool waiting() const noexcept { return errand_.running(); }

  private:
    void ask(std::string path);
    Loop &loop_;
    std::string path_;
    Work work_;
    Answer answer_;
    Errand errand_;
    bool again_ = false;
};

} // namespace minnow
