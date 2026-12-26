#pragma once

#include "fake_bus.hpp"

#include <sys/stat.h>

// polkit as Minnow sees it: the service that asks for passwords, and the helper
// that checks them.
namespace minnow::test {

// Listens on the helper's socket. The test says what it answers.
class FakeHelper {
  public:
    FakeHelper(Loop &loop, std::string path) : loop_(loop), path_(std::move(path)) {
        sockaddr_un address{.sun_family = AF_UNIX, .sun_path = {}};
        EXPECT_LT(path_.copy(address.sun_path, sizeof address.sun_path), sizeof address.sun_path);
        listener_.reset(socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC | SOCK_NONBLOCK, 0));
        EXPECT_EQ(bind(listener_.get(), reinterpret_cast<sockaddr *>(&address), sizeof address), 0);
        EXPECT_EQ(listen(listener_.get(), 8), 0);
        watch_ = std::move(*loop.watch(listener_.get(), EPOLLIN, [this](std::uint32_t) {
            socket_.reset(accept4(listener_.get(), nullptr, nullptr, SOCK_CLOEXEC | SOCK_NONBLOCK));
            ++attempts;
            listening = true;
            lines.clear();
            rest_.clear();
            reader_ = std::move(
                *loop_.watch(socket_.get(), EPOLLIN, [this](std::uint32_t) { receive(); }));
        }));
    }
    ~FakeHelper() { unlink(path_.c_str()); }
    FakeHelper(const FakeHelper &) = delete;
    FakeHelper &operator=(const FakeHelper &) = delete;

    void say(const std::string &text) const {
        EXPECT_EQ(send(socket_.get(), text.data(), text.size(), MSG_NOSIGNAL),
                  static_cast<ssize_t>(text.size()));
    }
    void vanish() {
        reader_ = {};
        socket_.reset();
    }

    int attempts = 0;
    // Of the newest attempt: the user, the cookie and then the answers.
    std::vector<std::string> lines;
    // Whether anybody still listens to the newest attempt.
    bool listening = false;
    // Runs after each line.
    std::function<void()> on_line;

  private:
    void receive() {
        std::array<char, 2048> buffer;
        const auto size = recv(socket_.get(), buffer.data(), buffer.size(), 0);
        if (size <= 0) {
            listening = false;
            vanish();
            return;
        }
        rest_.append(buffer.data(), static_cast<std::size_t>(size));
        for (std::size_t end = 0; (end = rest_.find('\n')) != std::string::npos;) {
            lines.push_back(rest_.substr(0, end));
            rest_.erase(0, end + 1);
            if (on_line) {
                on_line();
            }
        }
    }

    Loop &loop_;
    std::string path_;
    std::string rest_;
    Fd listener_;
    Fd socket_;
    Loop::Watch watch_;
    Loop::Watch reader_;
};

class FakePolkit {
  public:
    static constexpr const char *authority_path = "/org/freedesktop/PolicyKit1/Authority";
    static constexpr const char *authority = "org.freedesktop.PolicyKit1.Authority";

    FakePolkit(Loop &loop, const std::string &address)
        : peer(loop, address, {"org.freedesktop.PolicyKit1"}) {
        peer.on_call = [this](const Message &call) {
            if (call.interface() != authority) {
                return false;
            }
            auto reader = call.read();
            reader.inside([&](Reader &) {
                std::string_view kind;
                reader.read(kind);
                reader.dictionary([&](std::string_view key, Reader &value) {
                    if (kind == "unix-session" && key == "session-id") {
                        value.read(session);
                    }
                });
            });
            if (call.member() == "RegisterAuthenticationAgent") {
                ++requests;
                reader.read(locale);
                if (taken) {
                    peer.refuse(call, "org.freedesktop.PolicyKit1.Error.Failed",
                                "An authentication agent already exists for the given subject");
                    return true;
                }
                agent = call.sender();
                reader.read(path);
            } else {
                agent.clear();
            }
            peer.answer(call);
            tell();
            return true;
        };
    }

    // Says that something about polkit changed, such as its agents.
    void tell() const { peer.send(peer.signal(authority_path, authority, "Changed")); }

    struct Request {
        std::string cookie = "cookie";
        std::string message = "Authentication is needed";
        std::string pid = "1";
        std::vector<uid_t> users = {getuid()};
        std::string command = {};
    };
    // Asks for a password. The outcome is empty until the answer comes, then
    // "yes" or the name of the error.
    void ask(const Request &request) {
        auto message = peer.method(agent, path, "org.freedesktop.PolicyKit1.AuthenticationAgent",
                                   "BeginAuthentication");
        message.add("sssa{ss}s", "org.example.act", request.message.c_str(), "an-icon", 2U,
                    "polkit.subject-pid", request.pid.c_str(), "command_line",
                    request.command.c_str(), request.cookie.c_str());
        message.open('a', "(sa{sv})");
        for (const auto uid : request.users) {
            message.add("(sa{sv})", "unix-user", 1U, "uid", "u", uid);
        }
        outcomes[request.cookie].clear();
        peer.call(message.close(), [this, cookie = request.cookie](const Message &reply) {
            const auto *error = sd_bus_message_get_error(reply.get());
            outcomes[cookie] = error ? error->name : "yes";
        });
    }
    void cancel(const std::string &cookie) {
        peer.call(peer.method(agent, path, "org.freedesktop.PolicyKit1.AuthenticationAgent",
                              "CancelAuthentication")
                      .add("s", cookie.c_str()),
                  [](const Message &) {});
    }

    Peer peer;
    // Another agent is registered.
    bool taken = false;
    int requests = 0;
    std::string agent;
    std::string path;
    std::string session;
    std::string locale;
    std::map<std::string, std::string> outcomes;
};

} // namespace minnow::test
