#pragma once

#include "base/error.hpp"
#include "base/fd.hpp"
#include "base/loop.hpp"

#include <cstdint>
#include <functional>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace minnow {

// Has one person's password checked by polkit's own helper, which is the part that
// talks to PAM. Since version 127 it waits behind a socket. In older versions it
// is a program that anybody can start and that then runs as root.
//
// The helper tells polkit about a right password by itself. What it tells us is
// only for the prompt, so nobody gains anything by fooling Minnow.
class PolkitHelper {
  public:
    struct Paths {
        std::string socket = "/run/polkit/agent-helper.socket";
        std::vector<std::string> programs = {"/usr/lib/polkit-1/polkit-agent-helper-1",
                                             "/usr/libexec/polkit-agent-helper-1",
                                             "/usr/lib/policykit-1/polkit-agent-helper-1"};
    };
    enum class Outcome : std::uint8_t {
        accepted,
        refused,
        failed, // it vanished or said something that makes no sense
    };
    // All of them may call stop(), start() and answer(), or destroy this.
    struct Events {
        // It waits for answer(). Hidden: probably wants the password.
        std::function<void(std::string question, bool hidden)> asked;
        std::function<void(std::string text, bool error)> said;
        // Once for each successful start(), but not after stop().
        std::function<void(Outcome outcome)> ended;
    };

    // Why this cannot be an answer, if it cannot.
    static Result<void> check(std::span<const char> answer);
    // PAM would cut a longer one and take the rest as the next answer.
    static constexpr std::size_t longest_answer = 510;

    PolkitHelper(Loop &loop, Paths paths, Events events);
    ~PolkitHelper();
    PolkitHelper(const PolkitHelper &) = delete;
    PolkitHelper &operator=(const PolkitHelper &) = delete;

    // cookie: what polkit calls the request. Stops an earlier attempt.
    Result<void> start(const std::string &user, const std::string &cookie);
    bool running() const noexcept { return attempt_ != nullptr; }
    // Only after it asked. Goes straight from this memory to the helper.
    Result<void> answer(std::span<const char> text);
    void stop() noexcept;

  private:
    struct Attempt;
    struct Child;
    Result<Fd> start_program(const std::string &user);
    void read(Attempt &attempt);
    void take_line(Attempt &attempt, std::string_view line);
    void end(Outcome outcome);

    Loop &loop_;
    Paths paths_;
    // Shared, so that it outlives a callback that destroys this.
    std::shared_ptr<const Events> events_;
    std::shared_ptr<Attempt> attempt_;
    std::vector<std::unique_ptr<Child>> children_;
};

} // namespace minnow
