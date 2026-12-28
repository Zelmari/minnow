#pragma once

#include "base/error.hpp"
#include "base/loop.hpp"

#include <cstdint>
#include <functional>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace minnow::lock {

// Runs minnow-auth: one process for each attempt, one attempt at a time.
//
// Whatever that process does, the answer is only "accepted" if it said so in its
// last message and then ended by itself without an error.
class Checker {
  public:
    enum class Outcome : std::uint8_t {
        accepted,
        refused,
        failed, // it could not find out. The reason says why.
    };
    struct Events {
        // Waits for answer(). Hidden: probably wants the password.
        std::function<void(std::string_view question, bool hidden)> asked;
        std::function<void(std::string_view text, bool error)> said;
        // Once for each start(), but not after stop().
        std::function<void(Outcome outcome, std::string_view reason)> ended;
    };

    Checker(Loop &loop, std::string program, Events events);
    ~Checker();
    Checker(const Checker &) = delete;
    Checker &operator=(const Checker &) = delete;

    Result<void> start();
    bool running() const noexcept { return current_ != nullptr; }
    // Goes straight from this memory into a pipe.
    Result<void> answer(std::span<const char> text);
    // Ends the attempt, even if it hangs.
    void stop() noexcept;

  private:
    struct Process;
    void read(Process &process);
    bool take_messages(Process &process);
    void finish(Process &process);

    Loop &loop_;
    std::string program_;
    Events events_;
    // Also those that were told to end and have not done so yet.
    std::vector<std::unique_ptr<Process>> processes_;
    Process *current_ = nullptr;
};

} // namespace minnow::lock
