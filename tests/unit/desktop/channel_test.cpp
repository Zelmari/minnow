#include "desktop/channel.hpp"

#include "base/limits.hpp"
#include "server.hpp"

#include <cstring>

namespace minnow::desktop {
namespace {

using namespace std::chrono_literals;

std::string i3(std::uint32_t type, std::string_view body) {
    const auto size = static_cast<std::uint32_t>(body.size());
    std::string message = "i3-ipc";
    message.append(reinterpret_cast<const char *>(&size), sizeof(size));
    message.append(reinterpret_cast<const char *>(&type), sizeof(type));
    return message.append(body);
}

class ChannelTest : public SocketTest {
  protected:
    void connect(Channel::Framing framing) {
        const auto clients = server.clients.size();
        channel = std::move(*Channel::connect(
            *loop, folder.path + "/socket", framing,
            {.message =
                 [this](std::uint32_t type, std::string_view body) {
                     messages.emplace_back(std::to_string(type) + ":" + std::string(body));
                 },
             .closed = [this] { ++closed; }}));
        until([&] { return server.clients.size() > clients; });
    }
    void send(std::string_view text) { Server::send(*server.last(), text); }

    Server server{*loop, folder.path + "/socket"};
    std::unique_ptr<Channel> channel;
    std::vector<std::string> messages;
    int closed = 0;
};

TEST_F(ChannelTest, LinesArriveWholeHoweverTheyAreSplit) {
    connect(Channel::Framing::lines);
    send("one\ntw");
    until([&] { return messages.size() == 1; });
    send("o");
    loop->turn(1ms);
    send("\n\nthree\n");
    until([&] { return messages.size() == 4; });
    EXPECT_EQ(messages, (std::vector<std::string>{"0:one", "0:two", "0:", "0:three"}));
    EXPECT_EQ(closed, 0);
}

TEST_F(ChannelTest, I3MessagesArriveByteByByte) {
    connect(Channel::Framing::i3);
    const auto stream = i3(4, "tree") + i3(0x80000003, "") + i3(2, "last");
    for (const char c : stream) {
        send({&c, 1});
        loop->turn(1ms);
    }
    until([&] { return messages.size() == 3; });
    EXPECT_EQ(messages, (std::vector<std::string>{"4:tree", "2147483651:", "2:last"}));
}

TEST_F(ChannelTest, WholeAnswerEndsWithTheConnection) {
    connect(Channel::Framing::whole);
    channel->send("question");
    until([&] { return server.last()->received == "question"; });
    send("first\nsecond");
    loop->turn(1ms);
    EXPECT_TRUE(messages.empty());
    Server::close(*server.last());
    until([&] { return closed == 1; });
    EXPECT_EQ(messages, (std::vector<std::string>{"0:first\nsecond"}));
}

TEST_F(ChannelTest, SendAddsTheFraming) {
    connect(Channel::Framing::lines);
    channel->send("a");
    channel->send("b");
    until([&] { return server.last()->received == "a\nb\n"; });
    connect(Channel::Framing::i3);
    channel->send("body", 7);
    until([&] { return server.last()->received == i3(7, "body"); });
}

TEST_F(ChannelTest, SendsMoreThanTheSocketHolds) {
    connect(Channel::Framing::lines);
    const std::string large(400000, 'x');
    channel->send(large);
    channel->send("end");
    until([&] { return server.last()->received.ends_with("end\n"); });
    EXPECT_EQ(server.last()->received.size(), large.size() + 5);
    // It no longer waits for room to send, which would never let the loop sleep.
    const auto start = Loop::Clock::now();
    loop->turn(30ms);
    EXPECT_GE(Loop::Clock::now() - start, 30ms);
}

TEST_F(ChannelTest, GivesUpOnSomeoneWhoNeverReads) {
    connect(Channel::Framing::lines);
    server.last()->watch = {};
    const std::string part(100000, 'x');
    for (int i = 0; i < 40 && closed == 0; ++i) {
        channel->send(part);
        loop->turn(0ms);
    }
    EXPECT_EQ(closed, 1);
}

TEST_F(ChannelTest, ReportsTheEndOnce) {
    connect(Channel::Framing::lines);
    send("unfinished");
    Server::close(*server.last());
    until([&] { return closed == 1; });
    channel->send("into the void");
    loop->turn(1ms);
    EXPECT_EQ(closed, 1);
    EXPECT_TRUE(messages.empty());
}

TEST_F(ChannelTest, RefusesHugeMessages) {
    connect(Channel::Framing::lines);
    const std::string part(65536, 'x');
    std::size_t sent = 0;
    while (closed == 0 && sent <= limits::compositor_message * 2) {
        send(part);
        sent += part.size();
        loop->turn(0ms);
    }
    EXPECT_EQ(closed, 1);
    EXPECT_GT(sent, limits::compositor_message);
    EXPECT_TRUE(messages.empty());

    connect(Channel::Framing::i3);
    auto header = i3(4, "");
    const std::uint32_t size = 0xffffffff;
    std::memcpy(header.data() + 6, &size, sizeof(size));
    send(header);
    until([&] { return closed == 2; });
}

TEST_F(ChannelTest, RefusesWhatIsNotI3) {
    connect(Channel::Framing::i3);
    send(i3(1, "good") + "HTTP/1.1 200 OK");
    until([&] { return closed == 1; });
    EXPECT_EQ(messages, (std::vector<std::string>{"1:good"}));
}

TEST_F(ChannelTest, CallbacksMayDestroyIt) {
    for (const auto framing : {Channel::Framing::lines, Channel::Framing::i3}) {
        const auto clients = server.clients.size();
        std::unique_ptr<Channel> doomed;
        int calls = 0;
        doomed = std::move(*Channel::connect(*loop, folder.path + "/socket", framing,
                                             {.message =
                                                  [&](std::uint32_t, std::string_view) {
                                                      ++calls;
                                                      doomed.reset();
                                                      ++calls;
                                                  },
                                              .closed = [&] { calls += 100; }}));
        until([&] { return server.clients.size() > clients; });
        send(framing == Channel::Framing::i3 ? i3(1, "a") + i3(1, "b") : "a\nb\n");
        until([&] { return calls != 0; });
        EXPECT_EQ(calls, 2);
        EXPECT_EQ(doomed, nullptr);
    }
}

TEST_F(ChannelTest, FailsWithAReason) {
    const auto missing =
        Channel::connect(*loop, folder.path + "/none", Channel::Framing::lines, {});
    ASSERT_FALSE(missing);
    EXPECT_EQ(missing.error().message,
              "Could not connect to " + folder.path + "/none: No such file or directory");
    EXPECT_FALSE(Channel::connect(*loop, std::string(200, 'x'), Channel::Framing::lines, {}));
}

TEST_F(ChannelTest, KnowsWhoListens) {
    connect(Channel::Framing::lines);
    EXPECT_EQ(channel->peer(), getpid());
}

} // namespace
} // namespace minnow::desktop
