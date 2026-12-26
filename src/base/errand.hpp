#pragma once

#include "base/error.hpp"
#include "base/loop.hpp"

#include <cstdint>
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

// How long the shell waits for a drive before it goes on without the answer.
// Tests that count on the answer set more.
inline Loop::Duration drive_patience = std::chrono::milliseconds(100);

// Work with files in a process of its own, a copy of this one that ends
// afterwards. It costs about half a millisecond, so look at reach() first.
class Errand {
  public:
    // Sends a message to the shell.
    using Send = std::function<void(std::string_view message)>;
    // Runs in the other process. What it changes in memory is lost.
    using Work = std::function<void(const Send &send)>;
    // Gets all messages once the work has ended, or none if something went wrong.
    // With Options::early it is also called before that, with those since the
    // last call. It may destroy the errand.
    using Answer = std::function<void(std::vector<std::string> messages, bool ended)>;

    struct Options {
        // The file or folder it is about. If its drive is known not to answer,
        // nobody waits for it again.
        std::string path{};
        Work work{};
        Answer answer{};
        // Do not wait for the end before the answer.
        bool early = false;
        // Keeps this descriptor open for the work.
        int keep = -1;
        // For writing: it also ends its work if Minnow is killed, and if there
        // can be no other process, Minnow does the work itself.
        bool must_finish = false;
    };

    Errand() noexcept = default;
    // Starts it and returns at once. The answer comes from wait() or the loop.
    Errand(Loop &loop, Options options);
    Errand(Errand &&) noexcept = default;
    Errand &operator=(Errand &&other) noexcept;
    // Ends the process, whatever it is doing.
    ~Errand();

    bool running() const noexcept;
    // Waits for the end, but not after this moment. If the drive is known not to
    // answer, it waits only for work that must finish.
    void wait(Loop::Clock::time_point until);
    void wait() { wait(Loop::Clock::now() + drive_patience); }

    // For whoever needs the answer right now: returns what the work returns, or
    // fails with ETIMEDOUT if the drive does not answer in time.
    static Result<std::string> ask(const std::string &path,
                                   const std::function<std::string()> &work);

  private:
    struct State;
    std::shared_ptr<State> state_;
};

} // namespace minnow
