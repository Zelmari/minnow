#pragma once

#include "base/error.hpp"
#include "base/limits.hpp"
#include "base/loop.hpp"

#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <sys/types.h>
#include <vector>

namespace minnow {

// A program and how to start it.
struct Command {
    struct Variable {
        std::string name;
        std::optional<std::string> value{}; // nothing removes the variable
    };

    // The program comes first and is looked up in PATH. No shell is involved.
    std::vector<std::string> arguments{};
    // The folder it runs in. Empty means Minnow's own.
    std::string folder{};
    // Changes to the environment Minnow was started with.
    std::vector<Variable> environment{};

    static Command shell(std::string line);

    // Gives the program a token with which its window may take the focus, unless
    // the environment already has one. An empty token changes nothing.
    void add_activation_token(const std::string &token);
};

// Where a program is that a command names. Without a slash in it, that is the
// first in PATH, except in folders whose drive does not answer. If it is only a
// disk of this computer that is asleep, this fails with EAGAIN, because the one it
// has may be the right one. Relative paths start in the folder that the program
// will run in.
Result<std::string> find_program(const std::string &name, const std::string &folder = {});

// How a program ended.
struct Exit {
    int code = -1;  // -1 if a signal ended it
    int signal = 0; // 0 if it ended by itself
    bool timed_out = false;
    bool too_much_output = false; // only the start of it is here
    std::string output;           // both only with Process::Options::collect
    std::string errors;

    bool ok() const noexcept { return code == 0; }
};

// A program that belongs to Minnow, unless it stays. Destroying this stops the program and
// everything it started, also what it left in the background when it ended.
// Before Linux 6.9, that part stays.
class Process {
  public:
    using Line = std::function<void(std::string_view line)>;

    struct Options {
        // Called for each line, without its line break. Lines longer than
        // limits::command_line are cut. Empty means the output is thrown away.
        Line on_line{};
        // The same for error output. Empty means it goes where Minnow's own goes.
        Line on_error_line{};
        // Called once, after the last line.
        std::function<void(Exit exit)> on_exit{};
        // Returns output and errors in Exit. What a program writes after the
        // limit is thrown away.
        bool collect = false;
        std::size_t output_limit = limits::command_output;
        // Allows write(). Without it the program reads an empty file.
        bool input = false;
        // It keeps running when the Process is destroyed or Minnow ends. Then nobody
        // reads what it writes any more.
        bool stays = false;
        // The program is stopped after this time. Zero means never.
        Loop::Duration time_limit{};
    };

    Process() noexcept = default;
    Process(Process &&) noexcept = default;
    Process &operator=(Process &&other) noexcept;
    ~Process();

    explicit operator bool() const noexcept { return child_ != nullptr; }
    bool running() const noexcept;
    // Whether it has ended, but something it started has not.
    bool left_others() const noexcept;
    pid_t pid() const noexcept;

    // Queues text for the program. Fails if it ended, or reads too slowly.
    Result<void> write(std::string_view text);
    // Tells the program that no more input will come.
    void close_input() noexcept;
    // Sends a signal to the program only.
    void send_signal(int signal) noexcept;
    // Asks the program and everything it started to end, and forces them if
    // they take too long. on_exit still runs.
    void stop(Loop::Duration patience = default_patience) noexcept;

    static constexpr Loop::Duration default_patience = std::chrono::seconds(2);

  private:
    friend class Commands;
    struct Child;
    explicit Process(std::shared_ptr<Child> child) noexcept : child_(std::move(child)) {}
    std::shared_ptr<Child> child_;
};

// Starts programs and looks after them until they have ended. Minnow has one. It
// ignores SIGPIPE from then on, so writing to a program that ended is just an error.
class Commands {
  public:
    explicit Commands(Loop &loop);
    // Stops what is still running, which can take up to half a second.
    ~Commands();
    Commands(const Commands &) = delete;
    Commands &operator=(const Commands &) = delete;

    Result<Process> start(const Command &command, Process::Options options);
    // Starts a program that keeps running when Minnow ends, and returns its ID, which
    // is also that of its session. Its output is thrown away.
    Result<pid_t> launch(const Command &command);

  private:
    friend Process::Child;
    Loop &loop_;
    std::vector<std::shared_ptr<Process::Child>> children_;
};

// A launched program and what it has started, as far as they run and are still in
// the same control group as Minnow.
std::vector<pid_t> launched_processes(pid_t program);

} // namespace minnow
