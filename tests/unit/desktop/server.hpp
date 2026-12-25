#pragma once

#include "base/fd.hpp"
#include "base/loop.hpp"

#include <chrono>
#include <filesystem>
#include <functional>
#include <gtest/gtest.h>
#include <memory>
#include <string>
#include <string_view>
#include <sys/epoll.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <vector>

namespace minnow::desktop {

// A folder that disappears with the test.
class Folder {
  public:
    Folder() {
        std::string pattern = testing::TempDir() + "/minnow-XXXXXX";
        path = mkdtemp(pattern.data());
    }
    ~Folder() { std::filesystem::remove_all(path); }
    Folder(const Folder &) = delete;
    Folder &operator=(const Folder &) = delete;
    std::string path;
};

// Plays a compositor's socket.
class Server {
  public:
    struct Client {
        Fd fd;
        std::string received;
        Loop::Watch watch;
        bool closed = false;
    };

    Server(Loop &loop, const std::string &path) : loop_(loop), path_(path) {
        sockaddr_un address{.sun_family = AF_UNIX, .sun_path = {}};
        path.copy(address.sun_path, sizeof(address.sun_path) - 1);
        fd_.reset(socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC | SOCK_NONBLOCK, 0));
        EXPECT_EQ(bind(fd_.get(), reinterpret_cast<sockaddr *>(&address), sizeof(address)), 0);
        EXPECT_EQ(listen(fd_.get(), 16), 0);
        watch_ = std::move(*loop.watch(fd_.get(), EPOLLIN, [this](std::uint32_t) { accept(); }));
    }
    ~Server() { std::filesystem::remove(path_); }
    Server(const Server &) = delete;
    Server &operator=(const Server &) = delete;

    // Called with the client whenever it sent something.
    std::function<void(Client &)> on_receive;

    static void send(Client &client, std::string_view text) {
        while (!text.empty()) {
            const auto count = ::send(client.fd.get(), text.data(), text.size(), MSG_NOSIGNAL);
            if (count <= 0) {
                return;
            }
            text.remove_prefix(static_cast<std::size_t>(count));
        }
    }
    static void close(Client &client) {
        client.watch = {};
        client.fd.reset();
        client.closed = true;
    }
    // The last one that connected, unless it is gone.
    Client *last() const {
        return clients.empty() || clients.back()->closed ? nullptr : clients.back().get();
    }

    std::vector<std::unique_ptr<Client>> clients;

  private:
    void accept() {
        auto *client = clients.emplace_back(std::make_unique<Client>()).get();
        client->fd.reset(accept4(fd_.get(), nullptr, nullptr, SOCK_CLOEXEC));
        client->watch =
            std::move(*loop_.watch(client->fd.get(), EPOLLIN, [this, client](std::uint32_t) {
                char buffer[4096];
                const auto count = recv(client->fd.get(), buffer, sizeof(buffer), 0);
                if (count <= 0) {
                    client->closed = true;
                    client->watch = {};
                    return;
                }
                client->received.append(buffer, static_cast<std::size_t>(count));
                if (on_receive) {
                    on_receive(*client);
                }
            }));
    }

    Loop &loop_;
    std::string path_;
    Fd fd_;
    Loop::Watch watch_;
};

class SocketTest : public testing::Test {
  protected:
    void until(const std::function<bool()> &condition) {
        using namespace std::chrono_literals;
        const auto deadline = Loop::Clock::now() + 10s;
        while (!condition()) {
            ASSERT_LT(Loop::Clock::now(), deadline);
            loop->turn(20ms);
        }
    }
    Folder folder;
    std::unique_ptr<Loop> loop = std::move(*Loop::create());
};

} // namespace minnow::desktop
