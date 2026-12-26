#include "desktop/clipboard.hpp"

#include "base/limits.hpp"
#include "base/picture.hpp"
#include "support/compositor.hpp"

#include <array>
#include <csignal>
#include <ctime>
#include <fcntl.h>
#include <fstream>
#include <gtest/gtest.h>
#include <malloc.h>
#include <map>
#include <optional>
#include <stdexcept>
#include <unistd.h>

namespace minnow::desktop {
namespace {

using namespace std::chrono_literals;
using Texts = std::vector<std::string>;
using Data = std::map<std::string, std::string>;

const std::string plain = "text/plain;charset=utf-8";
const std::string hint = ClipboardHistory::password_hint;

class ClipboardHistoryTest : public testing::Test {
  protected:
    void SetUp() override {
        // A program that copies may find that nobody reads any more.
        signal(SIGPIPE, SIG_IGN);
        start({});
    }
    void TearDown() override {
        hold = {};
        history.reset();
        connection.reset();
        EXPECT_EQ(compositor->faults, Texts());
    }

    void start(test::Compositor::Options options) {
        hold = {};
        history.reset();
        connection.reset();
        compositor = std::make_unique<test::Compositor>(*loop, std::move(options));
        connection = std::move(*wayland::Connection::connect(*loop, compositor->connect()));
        history = std::make_unique<ClipboardHistory>(*connection);
    }
    void read() {
        hold = Source::Hold(*history);
        until([&] { return connection->ready(); });
        settle();
    }
    void stop_reading() {
        hold = {};
        Reactor::stop_unused_services();
        settle();
    }
    void until(const std::function<bool()> &condition) {
        const auto deadline = Loop::Clock::now() + 20s;
        while (!condition()) {
            if (Loop::Clock::now() > deadline) {
                throw std::runtime_error("nothing happened");
            }
            loop->turn(50ms);
        }
    }
    // Runs until both sides have handled everything the other one said.
    void settle() {
        for (int i = 0; i < 6; ++i) {
            bool done = false;
            connection->after_sync([&] { done = true; });
            until([&] { return done; });
        }
    }
    // Another program copies something.
    void offer(Data data) {
        compositor->offer(std::move(data));
        settle();
    }
    // What another program would paste.
    std::string paste(const std::string &type) {
        const auto pipe = compositor->paste(type);
        std::string pasted;
        until([&] {
            std::array<char, 65536> buffer;
            const auto length = ::read(pipe.get(), buffer.data(), buffer.size());
            if (length > 0) {
                pasted.append(buffer.data(), static_cast<std::size_t>(length));
            }
            return length == 0;
        });
        return pasted;
    }
    Texts previews() const {
        Texts texts;
        for (auto *entry : history->entries()) {
            texts.push_back(entry->preview());
        }
        return texts;
    }
    std::string current() const {
        auto *entry = history->current();
        return entry ? entry->picture() ? entry->type() : *entry->text() : "nothing";
    }

    std::unique_ptr<Loop> loop = Loop::create().value();
    Reactor reactor{*loop};
    std::unique_ptr<test::Compositor> compositor;
    std::unique_ptr<wayland::Connection> connection;
    std::unique_ptr<ClipboardHistory> history;
    Source::Hold hold;
};

TEST_F(ClipboardHistoryTest, KeepsTextNewestFirst) {
    compositor->offer({{plain, "before"}});
    read();
    EXPECT_TRUE(history->available());
    EXPECT_EQ(current(), "before");
    const auto now = std::time(nullptr);
    offer({{plain, "\n  two\nlines  "}, {"text/html", "<b>two</b>"}});
    offer({{"UTF8_STRING", "third"}});
    EXPECT_EQ(previews(), (Texts{"third", "two lines  ", "before"}));
    const auto all = history->entries();
    EXPECT_EQ(all[1]->text(), "\n  two\nlines  ");
    EXPECT_EQ(all[1]->type(), "text/plain");
    EXPECT_EQ(all[1]->size(), 14);
    EXPECT_GE(all[1]->time(), now);
    EXPECT_FALSE(all[1]->picture());
    EXPECT_EQ(all[0]->id(), 3);
    EXPECT_EQ(history->current(), all[0]);
    // The program that had copied it ends.
    offer({});
    EXPECT_EQ(current(), "nothing");
    EXPECT_EQ(history->entries().size(), 3U);
}

TEST_F(ClipboardHistoryTest, TheSameAgainMovesToTheFront) {
    read();
    offer({{plain, "a"}});
    offer({{plain, "b"}});
    const auto first = history->entries()[1]->id();
    offer({{plain, "a"}});
    EXPECT_EQ(previews(), (Texts{"a", "b"}));
    EXPECT_EQ(history->entries()[0]->id(), first);
    EXPECT_EQ(current(), "a");
}

TEST_F(ClipboardHistoryTest, KeepsPictures) {
    const std::string bytes("\x89PNG\r\n\0 not really", 18);
    read();
    offer({{"image/jpeg", "worse"}, {"image/png", bytes}, {"text/html", "<img>"}});
    ASSERT_EQ(current(), "image/png");
    auto *entry = history->current();
    EXPECT_FALSE(entry->text());
    EXPECT_EQ(entry->preview(), "");
    const auto name = entry->picture().value();
    const auto picture = Picture::find(name);
    ASSERT_NE(picture, nullptr);
    EXPECT_EQ(std::string(picture->content().file.begin(), picture->content().file.end()), bytes);
    // Text is worth more, such as that of cells in a table.
    offer({{"image/png", bytes}, {plain, "1\t2"}});
    EXPECT_EQ(current(), "1\t2");
    // It can be pasted again.
    EXPECT_TRUE(entry->copy());
    settle();
    EXPECT_EQ(compositor->source_types, Texts{"image/png"});
    EXPECT_EQ(paste("image/png"), bytes);
    EXPECT_EQ(current(), "image/png");
    EXPECT_EQ(history->entries().size(), 2U);
}

TEST_F(ClipboardHistoryTest, NeverKeepsSecrets) {
    read();
    offer({{plain, "public"}});
    offer({{plain, "hunter2"}, {hint, "secret"}});
    EXPECT_EQ(current(), "nothing");
    offer({{"image/png", "a code"}, {hint, "secret\n"}});
    offer({{plain, "no answer"}, {hint, ""}});
    EXPECT_EQ(previews(), Texts{"public"});
    offer({{plain, "harmless"}, {hint, "public"}});
    EXPECT_EQ(previews(), (Texts{"harmless", "public"}));
    // Nobody can see it while that is not clear yet either.
    compositor->stall_clipboard = true;
    offer({{plain, "hunter3"}, {hint, "secret"}});
    EXPECT_EQ(current(), "nothing");
    ASSERT_EQ(compositor->stalled.size(), 1U) << "the password itself must not be read";
    // The program ends without an answer.
    compositor->stalled.clear();
    settle();
    EXPECT_EQ(compositor->stalled.size(), 0U);
    EXPECT_EQ(previews().size(), 2U);
}

TEST_F(ClipboardHistoryTest, FindsTheHintBehindManyTypes) {
    read();
    Data data{{plain, "password"}, {hint, "secret"}};
    for (int i = 0; i < 100; ++i) {
        data["video/" + std::to_string(i)] = "x"; // after the text, before the hint
    }
    offer(data);
    EXPECT_EQ(current(), "nothing");
    EXPECT_EQ(previews(), Texts());
}

TEST_F(ClipboardHistoryTest, SkipsWhatIsOfNoUse) {
    read();
    offer({{plain, "a"}});
    for (const Data &data : {Data{{plain, ""}}, Data{{plain, " \n\t "}},
                             Data{{"application/x-color", "123"}}, Data{{"image/png", ""}}}) {
        offer(data);
        EXPECT_EQ(current(), "nothing");
        EXPECT_EQ(previews(), Texts{"a"});
        offer({{plain, "a"}});
    }
    offer({{plain, "broken \xff\xfe\x01 text"}});
    EXPECT_EQ(history->current()->text(), "broken \xff\xfe\x01 text");
    EXPECT_EQ(previews().front(), "broken \uFFFD\uFFFD  text");
}

TEST_F(ClipboardHistoryTest, ForgetsTheOldest) {
    read();
    for (const auto *text : {"1", "2", "3", "4"}) {
        offer({{plain, text}});
    }
    EXPECT_TRUE(history->set_limit(3));
    EXPECT_EQ(previews(), (Texts{"4", "3", "2"}));
    offer({{plain, "5"}});
    EXPECT_EQ(previews(), (Texts{"5", "4", "3"}));
    EXPECT_TRUE(history->set_limit(1));
    offer({{plain, "6"}});
    EXPECT_EQ(previews(), Texts{"6"});
    EXPECT_EQ(current(), "6");
}

// Sends more than fits into a pipe, as other programs do.
class LargeClipboardTest : public ClipboardHistoryTest {
  protected:
    void copy(const std::string &type, const std::string &data) {
        compositor->stall_clipboard = true;
        compositor->offer({{type, ""}});
        until([&] { return !compositor->stalled.empty(); });
        auto pipe = std::move(compositor->stalled.front());
        compositor->stalled.clear();
        fcntl(pipe.get(), F_SETFL, O_NONBLOCK);
        std::size_t sent = 0;
        bool refused = false;
        until([&] {
            const auto length = write(pipe.get(), data.data() + sent, data.size() - sent);
            sent += length > 0 ? static_cast<std::size_t>(length) : 0;
            refused = length < 0 && errno == EPIPE;
            return refused || sent == data.size();
        });
        pipe.reset();
        settle();
    }
    static std::string filled(std::size_t size, char with) { return std::string(size, with); }
};

TEST_F(LargeClipboardTest, KeepsAtMostSoManyBytes) {
    read();
    copy(plain, filled(limits::clipboard, 'x'));
    EXPECT_EQ(history->entries().size(), 1U);
    EXPECT_EQ(previews().front().size(), ClipboardHistory::preview_size);
    copy(plain, filled(limits::clipboard + 1, 'y'));
    EXPECT_EQ(current(), "nothing");
    EXPECT_EQ(history->entries().size(), 1U);

    static_assert(limits::clipboard_history == 2 * limits::clipboard_picture);
    copy("image/png", filled(limits::clipboard_picture, 'a'));
    EXPECT_EQ(history->entries().size(), 2U);
    copy("image/png", filled(limits::clipboard_picture, 'b'));
    EXPECT_EQ(history->entries().size(), 2U) << "the text has to go";
    copy("image/png", filled(limits::clipboard_picture + 1, 'c'));
    EXPECT_EQ(history->entries().size(), 2U);
    copy(plain, "small");
    EXPECT_EQ(history->entries().size(), 2U);
    EXPECT_EQ(current(), "small");
}

// Sanitizers keep freed memory on purpose.
#ifndef __SANITIZE_ADDRESS__
TEST_F(LargeClipboardTest, GivesMemoryBack) {
    // Without the pages of the program itself, which count as private or as shared
    // depending on whether another test runs the same program.
    const auto used = [] {
        std::ifstream file("/proc/self/smaps_rollup");
        std::size_t total = 0;
        for (std::string line; std::getline(file, line);) {
            if (line.starts_with("Anonymous:")) {
                total += std::stoul(line.substr(line.find_first_of("0123456789"))) * 1024;
            }
        }
        return total;
    };
    constexpr std::size_t megabyte = std::size_t{1} << 20, size = 10 * megabyte;
    // The kernel may use a huge page of 2 MiB at each end of the heap.
    constexpr std::size_t margin = 4 * megabyte;
    read();
    // The C library learns from this that such sizes are usual, and keeps them.
    copy("image/png", filled(limits::clipboard_picture, 'x'));
    history->clear();
    settle();
    malloc_trim(0);
    const auto before = used();
    ASSERT_GT(before, 0U);

    for (const char byte : {'a', 'b', 'c', 'd'}) {
        copy("image/png", filled(size, byte));
    }
    ASSERT_EQ(history->entries().size(), 3U);
    malloc_trim(0); // for what the test itself has used
    EXPECT_LT(used(), before + 3 * size + margin);
    history->entries()[1]->remove();
    EXPECT_LT(used(), before + 2 * size + margin);
    history->clear();
    settle();
    EXPECT_LT(used(), before + margin);
    copy("image/png", filled(size, 'e'));
    malloc_trim(0);
    stop_reading();
    EXPECT_LT(used(), before + margin);
}
#endif

TEST_F(ClipboardHistoryTest, CopiesText) {
    read();
    EXPECT_TRUE(history->copy("from Minnow"));
    settle();
    EXPECT_EQ(paste(plain), "from Minnow");
    EXPECT_EQ(current(), "from Minnow");
    offer({{plain, "other"}});
    EXPECT_TRUE(history->entries()[1]->copy());
    settle();
    EXPECT_EQ(paste(plain), "from Minnow");
    EXPECT_EQ(previews(), (Texts{"from Minnow", "other"}));
}

TEST_F(ClipboardHistoryTest, RemovesEntries) {
    read();
    offer({{plain, "a"}});
    offer({{plain, "b"}});
    history->entries()[1]->remove();
    settle();
    EXPECT_EQ(previews(), Texts{"b"});
    EXPECT_EQ(current(), "b");
    EXPECT_FALSE(compositor->clipboard.empty());
    history->entries()[0]->remove();
    EXPECT_EQ(current(), "nothing");
    settle();
    EXPECT_TRUE(compositor->clipboard.empty()) << "it could still be pasted";
    offer({{plain, "c"}});
    history->clear();
    settle();
    EXPECT_EQ(previews(), Texts());
    EXPECT_EQ(current(), "nothing");
    EXPECT_TRUE(compositor->clipboard.empty());
}

TEST_F(ClipboardHistoryTest, RemovingAnOldOneLeavesTheNewOne) {
    read();
    offer({{plain, "old"}});
    // Another program is slow to send what it has copied.
    compositor->stall_clipboard = true;
    offer({{plain, "new"}});
    ASSERT_EQ(compositor->stalled.size(), 1U);
    history->entries()[0]->remove();
    EXPECT_EQ(current(), "nothing");
    settle();
    EXPECT_FALSE(compositor->clipboard.empty());
    ASSERT_EQ(write(compositor->stalled.front().get(), "new", 3), 3);
    compositor->stalled.clear();
    until([&] { return current() == "new"; });
    // The same while it is not clear yet whether it is a secret.
    offer({{plain, "public"}, {hint, "no"}});
    history->entries()[0]->remove();
    settle();
    EXPECT_FALSE(compositor->clipboard.empty());
    compositor->stalled.clear();
    compositor->stall_clipboard = false;
    settle();
    // And if Minnow has just copied it itself.
    offer({{plain, "older"}});
    ASSERT_TRUE(history->copy("own"));
    history->entries()[0]->remove();
    settle();
    EXPECT_EQ(current(), "own");
    EXPECT_EQ(paste(plain), "own");
}

TEST_F(ClipboardHistoryTest, CopyingWhatIsThereKeepsItsFormats) {
    read();
    offer({{plain, "first"}});
    offer({{plain, "bold"}, {"text/html", "<b>bold</b>"}});
    EXPECT_TRUE(history->entries()[0]->copy());
    settle();
    EXPECT_EQ(compositor->data_source, nullptr) << "Minnow took it over";
    EXPECT_TRUE(compositor->clipboard.contains("text/html"));
    // It is needed once something else is there.
    EXPECT_TRUE(history->entries()[1]->copy());
    EXPECT_TRUE(history->entries()[0]->copy());
    settle();
    EXPECT_EQ(paste(plain), "bold");
}

TEST_F(ClipboardHistoryTest, NothingComesBackAfterItWasCleared) {
    read();
    compositor->stall_clipboard = true;
    offer({{plain, "slow"}});
    ASSERT_EQ(compositor->stalled.size(), 1U);
    history->clear();
    ASSERT_EQ(write(compositor->stalled.front().get(), "slow", 4), -1) << "nobody listens";
    compositor->stalled.clear();
    settle();
    EXPECT_EQ(previews(), Texts());
    // The same if the other program empties the clipboard.
    offer({{plain, "slow"}});
    ASSERT_EQ(compositor->stalled.size(), 1U);
    offer({});
    ASSERT_EQ(write(compositor->stalled.front().get(), "slow", 4), -1);
    compositor->stalled.clear();
    settle();
    EXPECT_EQ(previews(), Texts());
    EXPECT_EQ(current(), "nothing");
}

TEST_F(ClipboardHistoryTest, ReadsNothingUntilSomebodyIsInterested) {
    until([&] { return connection->ready(); });
    compositor->stall_clipboard = true;
    offer({{plain, "a"}});
    EXPECT_FALSE(history->available());
    EXPECT_TRUE(compositor->stalled.empty());
    compositor->stall_clipboard = false;
    read();
    EXPECT_EQ(current(), "a");
    stop_reading();
    EXPECT_TRUE(history->entries().empty());
    compositor->stall_clipboard = true;
    offer({{plain, "b"}});
    EXPECT_TRUE(compositor->stalled.empty());
    // It starts with what is on the clipboard then.
    compositor->stall_clipboard = false;
    read();
    EXPECT_EQ(previews(), Texts{"b"});
}

TEST_F(ClipboardHistoryTest, WhatMinnowCopiedStaysAfterNobodyReads) {
    read();
    EXPECT_TRUE(history->copy("stays"));
    settle();
    stop_reading();
    EXPECT_EQ(paste(plain), "stays");
    // Reading again finds it, without a new message from the compositor.
    read();
    EXPECT_EQ(current(), "stays");
    stop_reading();
    compositor->stall_clipboard = true;
    offer({{plain, "other"}});
    EXPECT_TRUE(compositor->stalled.empty());
    // Copying works without a reader, also right after something else was copied.
    compositor->stall_clipboard = false;
    EXPECT_TRUE(history->copy("one"));
    settle();
    compositor->offer({{plain, "other"}});
    until([&] { return !history->available(); });
    EXPECT_TRUE(history->copy("two"));
    settle();
    EXPECT_EQ(paste(plain), "two");
}

// An offer brings an ID that the compositor chose. If it is lost, one of the next
// offers ends the connection.
class ClipboardOffersTest : public ClipboardHistoryTest,
                            public testing::WithParamInterface<const char *> {
  protected:
    void SetUp() override {
        ClipboardHistoryTest::SetUp();
        start({.without = {"ext_data_control_manager_v1"}});
        compositor->announce(GetParam());
        until([&] { return connection->ready(); });
        lost_ = connection->on_lost.listen([](const Error &error) { FAIL() << error.message; });
    }

  private:
    Signal<const Error &>::Listener lost_;
};

TEST_P(ClipboardOffersTest, StopsWhileSomebodyCopies) {
    for (int i = 0; i < 5; ++i) {
        read();
        offer({{plain, "a"}});
        EXPECT_EQ(current(), "a");
        hold = {};
        Reactor::stop_unused_services();
        compositor->offer({{plain, "b"}}); // before it knows that nobody reads
        settle();
    }
    // It knows what was copied meanwhile, and has not read it before.
    read();
    EXPECT_EQ(current(), "b");
    EXPECT_EQ(previews(), Texts{"b"});
    offer({{plain, "c"}});
    offer({{plain, "d"}});
    EXPECT_EQ(previews(), (Texts{"d", "c", "b"}));
    EXPECT_EQ(compositor->clipboard_devices(), 1U) << "each start added one";
}

TEST_P(ClipboardOffersTest, OthersCopyTwiceAfterMinnow) {
    for (int i = 0; i < 5; ++i) {
        ASSERT_TRUE(history->copy("from a config"));
        settle();
        compositor->offer({{plain, "b"}});
        until([&] { return !history->available(); });
        compositor->offer({{plain, "c"}});
        settle();
    }
    EXPECT_EQ(compositor->clipboard_devices(), 1U);
    read();
    EXPECT_EQ(current(), "c");
}

TEST_P(ClipboardOffersTest, TheDeviceEndsWhileNobodyReads) {
    read();
    offer({{plain, "a"}});
    stop_reading();
    compositor->finish_clipboard();
    settle();
    read();
    EXPECT_TRUE(history->available());
    offer({{plain, "b"}});
    EXPECT_EQ(current(), "b");
    EXPECT_EQ(compositor->clipboard_devices(), 1U);
    // Also while somebody does.
    compositor->finish_clipboard();
    settle();
    EXPECT_TRUE(history->available());
    EXPECT_EQ(compositor->clipboard_devices(), 1U);
    ASSERT_TRUE(history->copy("again"));
    settle();
    EXPECT_EQ(paste(plain), "again");
}

TEST_P(ClipboardOffersTest, AnotherInputDevice) {
    for (const bool at_once : {true, false}) {
        read();
        offer({{plain, "a"}});
        auto &old = *compositor->seats.front();
        compositor->finish_clipboard();
        compositor->remove_seat(old);
        if (!at_once) {
            settle();
            EXPECT_FALSE(history->available());
        }
        compositor->add_seat(WL_SEAT_CAPABILITY_POINTER);
        settle();
        EXPECT_TRUE(history->available());
        offer({{plain, "b"}});
        EXPECT_EQ(current(), "b");
        history->clear();
        settle();
    }
}

INSTANTIATE_TEST_SUITE_P(, ClipboardOffersTest,
                         testing::Values("ext_data_control_manager_v1",
                                         "zwlr_data_control_manager_v1"),
                         [](const auto &name) { return std::string(name.param, 3); });

TEST_F(ClipboardHistoryTest, SaysWhenThereIsNone) {
    start({.without = {"ext_data_control_manager_v1"}});
    read();
    EXPECT_FALSE(history->available());
    const auto copied = history->copy("a");
    ASSERT_FALSE(copied);
    EXPECT_NE(copied.error().message.find("this compositor lacks"), std::string::npos);
    history->clear();
    compositor->announce("ext_data_control_manager_v1");
    settle();
    EXPECT_TRUE(history->available());
}

TEST_F(ClipboardHistoryTest, FollowsTheInputDevice) {
    start({.seat = false});
    read();
    EXPECT_FALSE(history->available());
    compositor->add_seat(WL_SEAT_CAPABILITY_POINTER);
    settle();
    EXPECT_TRUE(history->available());
    offer({{plain, "a"}});
    EXPECT_EQ(current(), "a");
}

TEST_F(ClipboardHistoryTest, SurvivesTheCompositor) {
    read();
    offer({{plain, "a"}});
    bool lost = false;
    const auto listener = connection->on_lost.listen([&](const Error &) { lost = true; });
    compositor->die();
    until([&] { return lost; });
    EXPECT_FALSE(history->available());
    EXPECT_EQ(current(), "nothing");
    EXPECT_EQ(previews(), Texts{"a"});
    EXPECT_FALSE(history->copy("b"));
    EXPECT_FALSE(history->entries()[0]->copy());
    history->entries()[0]->remove();
    history->clear();
    EXPECT_EQ(previews(), Texts());
}

TEST_F(ClipboardHistoryTest, NothingRunsWhenNothingIsCopied) {
    read();
    offer({{plain, "a"}});
    const auto start = Loop::Clock::now();
    loop->turn(400ms);
    EXPECT_GE(Loop::Clock::now() - start, 400ms);
}

} // namespace
} // namespace minnow::desktop
