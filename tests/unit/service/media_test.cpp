#include "service/media.hpp"

#include "fake_bus.hpp"

#include <gtest/gtest.h>

namespace minnow {
namespace {

using namespace test;

const std::string prefix = "org.mpris.MediaPlayer2.";
constexpr const char *path = "/org/mpris/MediaPlayer2";
constexpr const char *root = "org.mpris.MediaPlayer2";
constexpr const char *player_interface = "org.mpris.MediaPlayer2.Player";

Value metadata(const Properties &entries) {
    return [entries](sd_bus_message *message) {
        sd_bus_message_open_container(message, 'v', "a{sv}");
        auto wrapped = Message::adopt(sd_bus_message_ref(message));
        Peer::append(wrapped, entries);
        sd_bus_message_close_container(message);
    };
}

Value song(const std::string &title) {
    return metadata({{"mpris:trackid", value("s", "spotify:track:" + title)},
                     {"xesam:title", value("s", title)},
                     {"xesam:artist", value("as", 2, "Ann", "Bob")},
                     {"xesam:album", value("s", "Album")},
                     {"mpris:length", value("t", 200000000UL)},
                     {"mpris:artUrl", value("s", "https://example.org/" + title)}});
}

class MediaTest : public BusTest {
  protected:
    std::unique_ptr<Peer> start_player(const std::string &name, const std::string &status,
                                       const std::string &title) {
        auto peer = std::make_unique<Peer>(*loop, daemon.address(),
                                           std::vector<std::string>{prefix + name});
        peer->objects[path][root] = {{"Identity", value("s", "The " + name)},
                                     {"DesktopEntry", value("s", name + ".app")}};
        peer->objects[path][player_interface] = {{"PlaybackStatus", value("s", status)},
                                                 {"Metadata", song(title)},
                                                 {"Position", value("x", 10000000L)},
                                                 {"Volume", value("d", 0.5)},
                                                 {"CanPlay", value("b", 1)},
                                                 {"CanPause", value("b", 1)},
                                                 {"CanGoNext", value("b", 1)},
                                                 {"CanSeek", value("b", 1)},
                                                 {"LoopStatus", value("s", "Playlist")},
                                                 {"Shuffle", value("b", 0)}};
        auto *raw = peer.get();
        peer->on_call = [this, raw](const Message &call) {
            if (call.interface() != player_interface) {
                return false;
            }
            commands += std::string(call.member());
            auto reader = call.read();
            std::int64_t number = 0;
            if (std::string track; reader.read(track)) {
                commands += "(" + track + ")";
            }
            if (reader.read(number)) {
                commands += "(" + std::to_string(number) + ")";
            }
            commands += " ";
            raw->answer(call);
            return true;
        };
        return peer;
    }
    std::string active_title() {
        const auto *active = media.active();
        return active ? active->title : "";
    }
    std::string commands;
    Media media{bus};
    MediaClock clock{media};
};

TEST_F(MediaTest, ShowsWhatAPlayerSays) {
    const auto peer = start_player("one", "Paused", "First");
    const Source::Hold hold(media);
    until([&] { return media.active() && media.active()->name == "The one"; });
    const auto shown = *media.active();
    EXPECT_EQ(shown.id, "one");
    EXPECT_EQ(shown.app_id, "one.app");
    EXPECT_EQ(shown.status, PlayStatus::paused);
    EXPECT_EQ(shown.title, "First");
    EXPECT_EQ(shown.artist, "Ann, Bob");
    EXPECT_EQ(shown.album, "Album");
    EXPECT_EQ(shown.art_url, "https://example.org/First");
    EXPECT_EQ(shown.length, 200);
    EXPECT_EQ(shown.volume, 50);
    EXPECT_EQ(shown.shuffle, false);
    EXPECT_EQ(shown.repeat, Repeat::all);
    EXPECT_TRUE(shown.can_seek);
    EXPECT_FALSE(shown.can_previous);
    until([&] { return media.position("one") == 10; });
}

TEST_F(MediaTest, PicksThePlayerThatMatters) {
    const Source::Hold hold(media);
    settle();
    EXPECT_EQ(media.active(), nullptr);
    auto one = start_player("one", "Paused", "First");
    until([&] { return active_title() == "First"; });
    const auto two = start_player("two", "Playing", "Second");
    const auto copy = start_player("playerctld", "Playing", "Second");
    until([&] { return active_title() == "Second"; });
    settle();
    ASSERT_EQ(media.players().size(), 2U);
    EXPECT_EQ(media.players()[1].id, "one");
    // Pausing is activity too, so it stays in front.
    two->change(path, player_interface, {{"PlaybackStatus", value("s", "Paused")}});
    until([&] { return media.active()->status == PlayStatus::paused; });
    EXPECT_EQ(active_title(), "Second");
    one->change(path, player_interface, {{"PlaybackStatus", value("s", "Playing")}});
    until([&] { return active_title() == "First"; });
    one.reset();
    until([&] { return media.players().size() == 1; });
    EXPECT_EQ(active_title(), "Second");
    // It comes back under the same name.
    one = start_player("one", "Playing", "Third");
    until([&] { return active_title() == "Third"; });
}

TEST_F(MediaTest, ReportsANewTrackOnce) {
    const auto peer = start_player("one", "Playing", "First");
    int runs = 0;
    effects.add<Watch>(runs, [&] { media.active(); });
    until([&] { return media.active() && media.active()->name == "The one"; });
    settle();
    const int before = runs;
    const auto track = media.active()->track;
    // Piece by piece, as browsers do.
    peer->change(path, player_interface,
                 {{"Metadata", metadata({{"xesam:title", value("s", "New")}})}});
    peer->change(path, player_interface,
                 {{"Metadata", metadata({{"xesam:title", value("s", "New")},
                                         {"xesam:artist", value("s", "Cid")}})}});
    peer->change(path, player_interface,
                 {{"Metadata", metadata({{"xesam:title", value("s", "New")},
                                         {"xesam:artist", value("s", "Cid")},
                                         {"mpris:length", value("s", "90000000")}})}});
    until([&] { return active_title() == "New" && media.active()->length == 90; });
    EXPECT_EQ(media.active()->artist, "Cid");
    EXPECT_EQ(media.active()->track, track + 1);
    EXPECT_LE(runs - before, 3);
    // The same title with another id is another track.
    peer->change(path, player_interface,
                 {{"Metadata", metadata({{"xesam:title", value("s", "New")},
                                         {"mpris:trackid", value("o", "/track/2")}})}});
    until([&] { return media.active()->track == track + 2; });
}

TEST_F(MediaTest, KeepsUpWithAPlayerThatNeverStopsChanging) {
    const auto noisy = start_player("noisy", "Paused", "Noise");
    const auto good = start_player("good", "Playing", "Old");
    const Source::Hold hold(media);
    until([&] { return media.players().size() == 2 && active_title() == "Old"; });
    int step = 0;
    const auto during_changes = [&](Peer &peer, const std::function<bool()> &condition) {
        until([&] {
            peer.change(path, player_interface, {{"Volume", value("d", ++step % 100 / 1000.0)}});
            return condition();
        });
    };
    good->change(path, player_interface, {{"Metadata", song("New")}});
    during_changes(*noisy, [&] { return active_title() == "New"; });
    during_changes(*good, [&] { return media.active()->volume.value_or(99) < 10; });
}

TEST_F(MediaTest, WorksOutThePositionByItself) {
    const auto peer = start_player("one", "Playing", "First");
    const Source::Hold hold(media);
    until([&] { return media.position("one") >= 10; });
    const auto question = std::string("Get ") + path;
    until([&] { return peer->count(question) == 2; });
    settle();
    const auto start = Loop::Clock::now();
    const double before = *media.position("one");
    EXPECT_LE(wakeups(250ms), 0);
    const double moved = *media.position("one") - before;
    const std::chrono::duration<double> passed = Loop::Clock::now() - start;
    EXPECT_GE(moved, 0.25);
    EXPECT_LE(moved, passed.count());
    EXPECT_EQ(peer->count(question), 2U);

    // Double speed counts from now on, not for the past.
    peer->objects[path][player_interface]["Position"] = value("x", 20000000L);
    peer->change(path, player_interface, {{"Rate", value("d", 2.0)}});
    until([&] { return *media.position("one") >= 20; });
    EXPECT_LT(*media.position("one"), 60);

    peer->send(peer->signal(path, player_interface, "Seeked").add("x", 150000000L));
    until([&] { return *media.position("one") >= 150; });
    // Never past the end.
    peer->send(peer->signal(path, player_interface, "Seeked").add("x", 999000000L));
    until([&] { return *media.position("one") == 200; });
    until([&] { return peer->count(question) >= 4; });

    // Paused, it stands still.
    peer->objects[path][player_interface]["Position"] = value("x", 30000000L);
    peer->change(path, player_interface, {{"PlaybackStatus", value("s", "Paused")}});
    until([&] { return *media.position("one") == 30; });
    EXPECT_EQ(media.position("nobody"), std::nullopt);
}

TEST_F(MediaTest, DoesNotBelieveAPlayerThatAlwaysSaysZero) {
    const auto peer = start_player("one", "Playing", "First");
    const Source::Hold hold(media);
    const auto question = std::string("Get ") + path;
    until([&] { return media.position("one") >= 10 && peer->count(question) == 2; });
    peer->objects[path][player_interface]["Position"] = value("x", 0L);
    peer->change(path, player_interface, {{"PlaybackStatus", value("s", "Paused")}});
    until([&] { return peer->count(question) >= 4; });
    settle();
    EXPECT_GE(*media.position("one"), 10);
    // Unless we sent it there.
    media.seek_to("one", 0);
    until([&] { return *media.position("one") == 0; });
}

TEST_F(MediaTest, SendsCommands) {
    const auto peer = start_player("one", "Playing", "First");
    const Source::Hold hold(media);
    until([&] { return media.position("one") >= 10; });
    const auto expect = [&](const std::string &wanted) {
        until([&] { return commands.size() >= wanted.size(); });
        EXPECT_EQ(commands, wanted);
        commands.clear();
    };
    media.run("one", Media::Command::toggle);
    media.run("one", Media::Command::next);
    media.run("nobody", Media::Command::next);
    expect("Pause Next ");
    peer->change(path, player_interface, {{"CanPause", value("b", 0)}});
    until([&] { return !media.active()->can_pause; });
    media.run("one", Media::Command::toggle);
    expect("Stop ");
    peer->change(path, player_interface, {{"PlaybackStatus", value("s", "Paused")}});
    until([&] { return media.active()->status == PlayStatus::paused; });
    media.run("one", Media::Command::toggle);
    media.seek_by("one", -5);
    media.seek_by("one", std::numeric_limits<double>::infinity());
    expect("Play Seek(-5000000) ");

    // A track id that is not a path only allows relative steps.
    until([&] { return *media.position("one") == 10; });
    media.seek_to("one", 15);
    expect("Seek(5000000) ");
    peer->change(path, player_interface,
                 {{"Metadata", metadata({{"mpris:trackid", value("o", "/track/2")}})}});
    until([&] { return active_title().empty(); });
    media.seek_to("one", 15);
    expect("SetPosition(/track/2)(15000000) ");

    media.set_volume("one", 250);
    until([&] { return media.active()->volume == 100; });
    media.set_shuffle("one", true);
    until([&] { return media.active()->shuffle == true; });
    media.set_repeat("one", Repeat::track);
    until([&] { return media.active()->repeat == Repeat::track; });
    // A refused change never shows.
    peer->writable = false;
    media.set_volume("one", 10);
    settle();
    EXPECT_EQ(media.active()->volume, 100);
}

TEST_F(MediaTest, IgnoresNonsense) {
    const auto peer = start_player("one", "Dancing", "First");
    const Source::Hold hold(media);
    until([&] { return media.active() != nullptr; });
    EXPECT_EQ(media.active()->status, PlayStatus::stopped);
    EXPECT_EQ(media.position("one"), std::nullopt);
    peer->change(path, player_interface,
                 {{"PlaybackStatus", value("i", 5)},
                  {"Rate", value("d", -3.0)},
                  {"Volume", value("d", 1e300)},
                  {"LoopStatus", value("s", "Forever")},
                  {"Metadata", metadata({{"mpris:length", value("x", -1L)},
                                         {"mpris:trackid", value("(ii)", 1, 2)},
                                         {"xesam:artist", value("ai", 1, 1)},
                                         {"mpris:artUrl", value("s", std::string(9000, 'a'))},
                                         {"xesam:title", value("s", std::string(9000, 'b'))}})}});
    until([&] { return media.active()->title.size() == limits::text; });
    EXPECT_EQ(media.active()->length, std::nullopt);
    EXPECT_EQ(media.active()->artist, "");
    EXPECT_EQ(media.active()->art_url, "");
    EXPECT_EQ(media.active()->rate, 1);
    EXPECT_EQ(media.active()->volume, 1000);
    EXPECT_EQ(media.active()->repeat, std::nullopt);
    peer->change(path, player_interface, {{"Metadata", value("s", "none")}});
    until([&] { return media.active()->title.empty(); });
}

TEST_F(MediaTest, TheClockTicksOnlyWhilePlaying) {
    const auto peer = start_player("one", "Playing", "First");
    std::vector<std::optional<int>> seen;
    int runs = 0;
    effects.add<Watch>(runs, [&] { seen.push_back(clock.position()); });
    until([&] { return clock.position() == 10; });
    // The second question about the position may shift it a little.
    until([&] { return clock.position() == 13; });
    EXPECT_TRUE(std::ranges::is_sorted(seen));
    peer->objects[path][player_interface]["Position"] = value("x", 13500000L);
    peer->change(path, player_interface, {{"PlaybackStatus", value("s", "Paused")}});
    until([&] { return media.active()->status == PlayStatus::paused; });
    until([&] { return *media.position("one") == 13.5; });
    // Long enough for the last question.
    wakeups(400ms);
    settle();
    EXPECT_EQ(wakeups(1500ms), 0);
    EXPECT_EQ(clock.position(), 13);
}

TEST_F(MediaTest, TheClockSurvivesAStrangeRate) {
    int runs = 0;
    for (const double rate : {1e-300, 1e-12, 1e300}) {
        const auto peer = start_player("one", "Playing", "First");
        peer->objects[path][player_interface]["Rate"] = value("d", rate);
        auto &scope = effects.add<Scope>();
        scope.add<Watch>(runs, [&] { clock.position(); });
        until([&] { return clock.position() == 10; });
        wakeups(300ms);
        EXPECT_LT(wakeups(1s), 10) << rate;
        effects.remove(scope);
        Reactor::stop_unused_services();
    }
}

} // namespace
} // namespace minnow
