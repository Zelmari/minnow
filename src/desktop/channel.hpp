#pragma once

#include "base/error.hpp"
#include "base/fd.hpp"
#include "base/loop.hpp"

#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <string_view>

namespace minnow::desktop {

// A connection to a compositor's Unix socket that never blocks. It ends by
// itself when a message is too large or malformed, when the other side closes
// it, and when it cannot send.
class Channel {
  public:
    enum class Framing : std::uint8_t {
        // One message on each line.
        lines,
        // i3's format, which Sway uses: a header with the size and the type.
        i3,
        // One message, which ends when the other side closes.
        whole,
    };
    // The body is valid until the callback returns. The type is only used by i3's
    // format.
    using MessageCallback = std::function<void(std::uint32_t type, std::string_view body)>;
    struct Handler {
        MessageCallback message;
        // Nothing follows this. With Framing::whole it is normal.
        std::function<void()> closed;
    };

    // Callbacks run from the loop, never from within connect() or send(), and
    // may destroy the channel.
    static Result<std::unique_ptr<Channel>> connect(Loop &loop, const std::string &path,
                                                    Framing framing, Handler handler);
    Channel(const Channel &) = delete;
    Channel &operator=(const Channel &) = delete;
    ~Channel();

    // Adds the newline or header.
    void send(std::string_view message, std::uint32_t type = 0);
    // The process that listens on the socket, or 0.
    int peer() const noexcept;

  private:
    Channel(Loop &loop, Fd fd, Framing framing, Handler handler) noexcept;
    void ready(std::uint32_t events);
    bool receive();
    bool take_messages(const MessageCallback &callback);
    bool flush();
    void fail();

    Fd fd_;
    Framing framing_;
    Handler handler_;
    std::string input_;
    // The part of the input in which there is no end of a message.
    std::size_t searched_ = 0;
    std::string output_;
    Loop::Watch watch_;
    Loop::Timer failure_;
    // Set while a callback runs, to notice that it destroyed the channel.
    bool *destroyed_ = nullptr;
};

} // namespace minnow::desktop
