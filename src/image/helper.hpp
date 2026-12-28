#pragma once

#include "base/fd.hpp"
#include "base/loop.hpp"
#include "image/protocol.hpp"

#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <vector>

namespace minnow::image {

// Runs minnow-image while there is something to decode. Requests that come
// close together share one run, and the helper is gone soon after the last answer,
// unless it has to keep an eye on processes that wait for a dead drive.
class Helper {
  public:
    struct Answer {
        wire::Reply reply;
        std::string message;
        Fd pixels;
    };
    // Runs once for each request, always from the loop.
    using Done = std::function<void(std::uint32_t id, Answer answer)>;

    struct Options {
        std::string program;
        // How long the helper waits for more work.
        Loop::Duration linger;
        // Without any answer for this long, the helper is stopped. It limits
        // each file itself, so this only happens if the disk does not respond.
        Loop::Duration patience;
    };

    Helper(Loop &loop, Options options, Done done);
    ~Helper();
    Helper(const Helper &) = delete;
    Helper &operator=(const Helper &) = delete;

    // The message is a wire::Request with its texts. It goes out on the next turn.
    // The file goes with it, if there is one.
    void send(std::uint32_t id, std::string message, Fd file = {});
    // Forgets a request that has not gone out yet. Returns whether it had not.
    bool cancel(std::uint32_t id);
    // Whether a helper process exists.
    bool running() const noexcept { return process_ != nullptr || !ending_.empty(); }

  private:
    struct Process;
    struct Item {
        std::uint32_t id;
        std::string message;
        Fd file;
        bool again = false;   // a helper stopped while it had this
        bool alone = false;   // not together with others, because it may be the reason
        bool waiting = false; // see wire::Status, it does not count for the limit
    };
    // What to do with the requests that a stopped helper had. None goes out more
    // than twice.
    enum class Retry : std::uint8_t { no, together, alone };

    Result<void> start();
    void flush();
    void receive();
    // The helper closed its end, by crashing or being stopped.
    void lost(const char *reason, Retry retry);
    // Lets the helper exit.
    void release();
    void reaped(const Process *process);
    void answer_all(const std::vector<std::uint32_t> &ids, const std::string &message);

    Loop &loop_;
    Options options_;
    Done done_;
    std::unique_ptr<Process> process_;
    // Helpers that were told to exit and have not done so yet.
    std::vector<std::unique_ptr<Process>> ending_;
    std::vector<Item> queue_;
    std::vector<Item> sent_;
    Loop::Timer flush_;
    Loop::Timer linger_;
    Loop::Timer patience_;
};

} // namespace minnow::image
