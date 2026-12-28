#include "service/audio.hpp"

#include "../support/loop_fixture.hpp"
#include "api/audio.hpp"
#include "base/process.hpp"

#include <algorithm>
#include <csignal>
#include <cstdlib>
#include <filesystem>
#include <limits>
#include <unistd.h>

namespace minnow {
namespace {

using namespace std::chrono_literals;
using ItemKind = AudioItem::Kind;

struct Reader : Effect {
    explicit Reader(std::function<void()> body) : body(std::move(body)) {}
    void run() override { body(); }
    std::function<void()> body;
};

constexpr std::string_view server_config = R"(
context.properties = { core.daemon = true core.name = pipewire-0 support.dbus = false }
context.spa-libs = {
    audio.convert.* = audioconvert/libspa-audioconvert
    audio.adapt = audioconvert/libspa-audioconvert
    support.* = support/libspa-support
}
context.modules = [
    { name = libpipewire-module-protocol-native }
    { name = libpipewire-module-metadata }
    { name = libpipewire-module-spa-node-factory }
    { name = libpipewire-module-client-node }
    { name = libpipewire-module-client-device }
    { name = libpipewire-module-access }
    { name = libpipewire-module-adapter }
    { name = libpipewire-module-link-factory }
    { name = libpipewire-module-session-manager }
]
context.objects = [
    { factory = spa-node-factory args = {
        factory.name = support.node.driver node.name = Dummy node.group = pipewire.dummy
        priority.driver = 20000 } }
    { factory = adapter args = {
        factory.name = support.null-audio-sink node.name = speakers object.linger = true
        node.description = "Desk Speakers" media.class = Audio/Sink audio.position = [ FL FR ]
        priority.session = 1000 } }
    { factory = adapter args = {
        factory.name = support.null-audio-sink node.name = "head \"phones\"" object.linger = true
        node.description = Headphones media.class = Audio/Sink audio.position = [ FL FR ]
        priority.session = 900 } }
    { factory = adapter args = {
        factory.name = support.null-audio-sink node.name = mic object.linger = true
        node.description = Microphone media.class = Audio/Source/Virtual audio.position = [ MONO ]
        } }
]
)";

// Runs a PipeWire and a WirePlumber of its own, without any hardware.
class AudioTest : public testing::LoopFixture {
  protected:
    void SetUp() override {
        for (const char *program : {"pipewire", "wireplumber", "wpctl", "pw-cat"}) {
            if (std::system((std::string("command -v ") + program + " >/dev/null").c_str()) != 0) {
                GTEST_SKIP() << program << " is not installed";
            }
        }
        // Nothing here may reach the sound of the person who runs the tests.
        for (const char *name : {"PIPEWIRE_RUNTIME_DIR", "XDG_RUNTIME_DIR", "HOME",
                                 "XDG_CONFIG_HOME", "XDG_STATE_HOME"}) {
            setenv(name, folder.c_str(), 1);
        }
        for (const char *name : {"DBUS_SESSION_BUS_ADDRESS", "DBUS_SYSTEM_BUS_ADDRESS"}) {
            setenv(name, "unix:path=/dev/null", 1);
        }
        unsetenv("PIPEWIRE_REMOTE");
        put("server.conf", server_config);
        start_server();
    }

    void start_server() {
        server = start("exec pipewire -c " + path("server.conf"));
        ASSERT_TRUE(until([&] { return std::filesystem::exists(path("pipewire-0")); }));
        manager = start("exec wireplumber -p policy");
        ASSERT_TRUE(until([&] { return run("pw-metadata").contains("default.audio.source"); }))
            << text_of(path("log"));
    }

    void stop_server() {
        manager.send_signal(SIGKILL);
        server.send_signal(SIGKILL);
        ASSERT_TRUE(until([&] { return !manager.running() && !server.running(); }));
        std::filesystem::remove(path("pipewire-0"));
    }

    Process start(const std::string &line) {
        auto process = commands.start(Command::shell("exec 2>>" + path("log") + "; " + line), {});
        EXPECT_TRUE(process);
        return std::move(*process);
    }

    std::string run(const std::string &line) {
        std::optional<Exit> result;
        const auto process = commands.start(
            Command::shell(line), {.on_exit = [&](Exit exit) { result = std::move(exit); },
                                   .collect = true,
                                   .time_limit = 10s});
        EXPECT_TRUE(process);
        EXPECT_TRUE(until([&] { return result.has_value(); }));
        return result ? result->output : "";
    }

    // Reads everything, like a mixer would.
    void read_all() {
        scope.add<Reader>([this] {
            ready = audio->available();
            output = audio->current_output();
            input = audio->current_input();
            for (auto *list : {&outputs, &inputs, &playing, &recording}) {
                list->clear();
            }
            for (const auto &[kind, list] : {std::pair{ItemKind::output, &outputs},
                                             {ItemKind::input, &inputs},
                                             {ItemKind::playback, &playing},
                                             {ItemKind::recording, &recording}}) {
                for (const auto id : audio->all(kind)) {
                    if (const auto *item = audio->get(id)) {
                        list->push_back({id, *item});
                    }
                }
            }
            ++runs;
        });
    }

    struct Item {
        Audio::Id id;
        AudioItem item;
    };
    static const Item *named(const std::vector<Item> &list, std::string_view name) {
        const auto found =
            std::ranges::find(list, name, [](const Item &item) { return item.item.description; });
        return found == list.end() ? nullptr : &*found;
    }
    bool all_ready() const {
        return ready && outputs.size() == 2 && inputs.size() == 1 && output != 0 && input != 0;
    }
    int percent(const std::vector<Item> &list, std::string_view name) const {
        const auto *item = named(list, name);
        return item ? item->item.percent : -1;
    }

    static bool loaded() { return text_of("/proc/self/maps").contains("libpipewire"); }

    Commands commands{*loop};
    FileWatcher watcher{*loop};
    Reactor reactor{*loop};
    std::unique_ptr<Audio> audio = std::make_unique<Audio>(*loop, watcher, path("pipewire-0"));
    Scope scope;
    Process server, manager;
    bool ready = false;
    Audio::Id output = 0, input = 0;
    std::vector<Item> outputs, inputs, playing, recording;
    int runs = 0;
};

TEST_F(AudioTest, ShowsDevices) {
    run("wpctl set-volume @DEFAULT_AUDIO_SINK@ 40%");
    read_all();
    ASSERT_TRUE(until([&] { return all_ready(); }));
    const auto *speakers = named(outputs, "Desk Speakers");
    ASSERT_TRUE(speakers);
    EXPECT_EQ(speakers->id, output);
    EXPECT_EQ(speakers->item.name, "speakers");
    EXPECT_EQ(speakers->item.percent, 40);
    EXPECT_EQ(speakers->item.icon, "audio-speakers");
    EXPECT_FALSE(speakers->item.muted);
    EXPECT_FALSE(speakers->item.bluetooth);
    EXPECT_TRUE(named(outputs, "Headphones"));
    ASSERT_TRUE(named(inputs, "Microphone"));
    EXPECT_EQ(named(inputs, "Microphone")->id, input);
    EXPECT_EQ(named(inputs, "Microphone")->item.icon, "audio-input-microphone");
    EXPECT_TRUE(playing.empty());
    EXPECT_FALSE(audio->get(12345));
}

TEST_F(AudioTest, FollowsWpctl) {
    read_all();
    ASSERT_TRUE(until([&] { return all_ready(); }));
    run("wpctl set-volume @DEFAULT_AUDIO_SINK@ 0.73");
    EXPECT_TRUE(until([&] { return percent(outputs, "Desk Speakers") == 73; }));
    run("wpctl set-mute @DEFAULT_AUDIO_SINK@ 1");
    EXPECT_TRUE(until([&] { return named(outputs, "Desk Speakers")->item.muted; }));
    EXPECT_EQ(percent(outputs, "Desk Speakers"), 73);
    EXPECT_EQ(percent(outputs, "Headphones"), 100);
    run("wpctl set-volume @DEFAULT_AUDIO_SINK@ 1.3");
    EXPECT_TRUE(until([&] { return percent(outputs, "Desk Speakers") == 130; }));
}

TEST_F(AudioTest, SetsWhatWpctlShows) {
    read_all();
    ASSERT_TRUE(until([&] { return all_ready(); }));
    ASSERT_TRUE(audio->set_volume(output, 55));
    EXPECT_EQ(audio->get(output)->percent, 55) << "it can be read at once";
    ASSERT_TRUE(audio->set_muted(output, true));
    EXPECT_TRUE(until(
        [&] { return run("wpctl get-volume @DEFAULT_AUDIO_SINK@") == "Volume: 0.55 [MUTED]\n"; }));
    ASSERT_TRUE(audio->toggle_muted(output));
    ASSERT_TRUE(audio->change_volume(output, 5));
    ASSERT_TRUE(audio->change_volume(output, 5));
    EXPECT_TRUE(
        until([&] { return run("wpctl get-volume @DEFAULT_AUDIO_SINK@") == "Volume: 0.65\n"; }));
    ASSERT_TRUE(audio->set_volume(input, 20));
    EXPECT_TRUE(
        until([&] { return run("wpctl get-volume @DEFAULT_AUDIO_SOURCE@") == "Volume: 0.20\n"; }));
    // Once PipeWire has the last word again, nothing jumps.
    run_for(500ms);
    EXPECT_EQ(percent(outputs, "Desk Speakers"), 65);
    EXPECT_EQ(percent(inputs, "Microphone"), 20);
}

TEST_F(AudioTest, KeepsVolumesInRange) {
    read_all();
    ASSERT_TRUE(until([&] { return all_ready(); }));
    const auto after = [&](const Result<void> &result) {
        EXPECT_TRUE(result);
        return audio->get(output)->percent;
    };
    EXPECT_EQ(after(audio->set_volume(output, 1000)), 150);
    EXPECT_EQ(after(audio->change_volume(output, 5)), 150) << "it was louder already";
    EXPECT_EQ(after(audio->change_volume(output, -60)), 90);
    EXPECT_EQ(after(audio->change_volume(output, 20)), 100);
    EXPECT_EQ(after(audio->change_volume(output, 20, 120)), 120);
    EXPECT_EQ(after(audio->set_volume(output, -5)), 0);
    EXPECT_EQ(after(audio->change_volume(output, -5)), 0);
    EXPECT_FALSE(audio->set_volume(output, std::numeric_limits<double>::quiet_NaN()));
    EXPECT_FALSE(audio->change_volume(output, std::numeric_limits<double>::infinity()));
    EXPECT_EQ(audio->set_volume(99999, 10).error().message, "This audio device or program is gone");
}

TEST_F(AudioTest, KeepsTheBalance) {
    const auto volumes = [&] {
        return run("pw-dump speakers | tr -d ' \\n' | "
                   "grep -o '\"channelVolumes\":\\[[^]]*' | head -1");
    };
    run("pw-cli set-param speakers Props '{ channelVolumes: [ 0.125, 0.0625 ] }'");
    ASSERT_TRUE(until([&] { return volumes().contains("[0.125000,0.062500"); })) << volumes();
    read_all();
    ASSERT_TRUE(until([&] { return all_ready(); }));
    EXPECT_EQ(percent(outputs, "Desk Speakers"), 50) << "the loudest channel";
    ASSERT_TRUE(audio->set_volume(output, 0));
    ASSERT_TRUE(until([&] { return volumes().contains("[0.000000,0.000000"); })) << volumes();
    run_for(500ms);
    ASSERT_TRUE(audio->set_volume(output, 100));
    ASSERT_TRUE(until([&] { return volumes().contains("[1.000000,0.500000"); })) << volumes();
}

TEST_F(AudioTest, SwitchesTheDefault) {
    read_all();
    ASSERT_TRUE(until([&] { return all_ready(); }));
    const auto headphones = named(outputs, "Headphones")->id;
    ASSERT_NE(output, headphones);
    ASSERT_TRUE(audio->set_default(headphones));
    EXPECT_TRUE(until([&] { return output == headphones; }));
    EXPECT_TRUE(run("wpctl inspect @DEFAULT_AUDIO_SINK@").contains("Headphones"));
    run("wpctl set-default $(pw-cli ls speakers | sed -n 's/.*id \\([0-9]*\\),.*/\\1/p')");
    EXPECT_TRUE(until([&] { return output == named(outputs, "Desk Speakers")->id; }));
}

TEST_F(AudioTest, ShowsProgramsOnlyWhileSomeoneLooks) {
    const auto player = start("exec pw-cat -p --raw -P '{ application.name = Player media.name = "
                              "\"A Song\" application.icon-name = music application.id = "
                              "org.test.Player }' - < /dev/zero");
    const auto recorder =
        start("exec pw-cat -r --raw -P '{ application.name = Recorder }' - > /dev/null");
    read_all();
    ASSERT_TRUE(until([&] { return named(playing, "Player") && named(recording, "Recorder"); }));
    const auto id = named(playing, "Player")->id;
    EXPECT_EQ(named(playing, "Player")->item.detail, "A Song");
    EXPECT_EQ(named(playing, "Player")->item.icon, "music");
    EXPECT_EQ(named(playing, "Player")->item.app_id, "org.test.Player");
    ASSERT_TRUE(until([&] { return percent(playing, "Player") == 100; }));
    ASSERT_TRUE(audio->set_volume(id, 30));
    EXPECT_TRUE(until([&] { return run("wpctl status").contains("Player"); }));
    EXPECT_TRUE(until([&] {
        return run("wpctl get-volume $(pw-cli ls Node | grep -B9 'application.name = \"Player\"' | "
                   "sed -n 's/.*id \\([0-9]*\\),.*/\\1/p' | tail -1)")
            .contains("0.30");
    }));
    EXPECT_FALSE(audio->set_default(id));

    scope.clear();
    scope.add<Reader>([&] { static_cast<void>(audio->current_output()); });
    // The next news about the program shows that nobody needs it.
    run("pw-cli set-param $(pw-cli ls Node | grep -B9 'application.name = \"Player\"' | "
        "sed -n 's/.*id \\([0-9]*\\),.*/\\1/p' | tail -1) Props '{ mute: true }'");
    EXPECT_TRUE(until([&] { return audio->get(id) == nullptr; }));
    scope.clear();
    read_all();
    EXPECT_TRUE(
        until([&] { return named(playing, "Player") && named(playing, "Player")->item.muted; }));
}

TEST_F(AudioTest, SurvivesARestart) {
    read_all();
    ASSERT_TRUE(until([&] { return all_ready(); }));
    const auto old = output;
    stop_server();
    ASSERT_TRUE(until([&] { return !ready; }));
    EXPECT_EQ(output, 0U);
    EXPECT_TRUE(outputs.empty());
    EXPECT_FALSE(audio->get(old));
    start_server();
    ASSERT_TRUE(until([&] { return all_ready(); }));
    EXPECT_NE(output, old);
    ASSERT_TRUE(audio->set_volume(output, 25));
    EXPECT_TRUE(
        until([&] { return run("wpctl get-volume @DEFAULT_AUDIO_SINK@") == "Volume: 0.25\n"; }));
}

TEST_F(AudioTest, KeepsTheConnectionAfterARestart) {
    read_all();
    ASSERT_TRUE(until([&] { return all_ready(); }));
    stop_server();
    ASSERT_TRUE(until([&] { return !ready; }));
    start_server();
    ASSERT_TRUE(until([&] { return all_ready(); }));
    // Longer than the wait before another attempt, which is not needed any more.
    int lost = 0;
    const auto hook = loop->on_prepare([&] { lost += audio->get(output) ? 0 : 1; });
    run_for(500ms);
    EXPECT_EQ(lost, 0);
}

TEST_F(AudioTest, WaitsForPipeWire) {
    stop_server();
    read_all();
    int wakeups = 0;
    loop->turn(0ms);
    const auto hook = loop->on_prepare([&] { ++wakeups; });
    run_for(1500ms);
    EXPECT_FALSE(ready);
    EXPECT_LE(wakeups, 2) << "it must not keep trying";
    start_server();
    EXPECT_TRUE(until([&] { return all_ready(); }));
}

TEST_F(AudioTest, SurvivesTheSessionManagerRestarting) {
    read_all();
    ASSERT_TRUE(until([&] { return all_ready(); }));
    manager.send_signal(SIGKILL);
    ASSERT_TRUE(until([&] { return !manager.running(); }));
    EXPECT_TRUE(until([&] { return output == 0; }));
    EXPECT_TRUE(ready);
    EXPECT_FALSE(outputs.empty());
    manager = start("exec wireplumber -p policy");
    EXPECT_TRUE(until([&] { return all_ready(); }));
}

TEST_F(AudioTest, FollowsADeviceThatReturnsWithTheSameName) {
    // A Bluetooth headset does this when it switches between music and calls.
    const auto create = [](std::string_view channels) {
        return "pw-cli create-node adapter '{ factory.name = support.null-audio-sink node.name = "
               "headset node.description = Headset media.class = Audio/Sink object.linger = true "
               "priority.session = 5000 audio.position = " +
               std::string(channels) + " }'";
    };
    read_all();
    ASSERT_TRUE(until([&] { return all_ready(); }));
    run(create("[ FL FR ]"));
    ASSERT_TRUE(until([&] { return named(outputs, "Headset"); }));
    const auto first = named(outputs, "Headset")->id;
    ASSERT_TRUE(until([&] { return output == first; }));
    ASSERT_TRUE(audio->set_volume(first, 50));
    run("pw-cli destroy headset; " + create("[ MONO ]"));
    ASSERT_TRUE(
        until([&] { return named(outputs, "Headset") && named(outputs, "Headset")->id != first; }));
    ASSERT_TRUE(until([&] { return output == named(outputs, "Headset")->id; }));
    EXPECT_FALSE(audio->set_volume(first, 10));
    ASSERT_TRUE(audio->set_volume(output, 35));
    EXPECT_TRUE(
        until([&] { return run("wpctl get-volume @DEFAULT_AUDIO_SINK@") == "Volume: 0.35\n"; }));
}

// A sound card with speakers and a socket for headphones. It writes down which
// volumes it is told.
class SoundCardTest : public AudioTest {
  protected:
    void SetUp() override {
        AudioTest::SetUp();
        if (IsSkipped()) {
            return;
        }
        const char *program = std::getenv("FAKE_SOUND_CARD");
        ASSERT_TRUE(program);
        auto started = commands.start(
            {.arguments = {program}},
            {.on_line = [&](std::string_view line) { said.emplace_back(line); }, .input = true});
        ASSERT_TRUE(started);
        card = std::move(*started);
        ASSERT_TRUE(until([&] { return !said.empty(); }));
        ASSERT_TRUE(said[0].starts_with("device "));
        run("pw-cli create-node adapter '{ factory.name = support.null-audio-sink node.name = "
            "card-out node.description = Card media.class = Audio/Sink object.linger = true "
            "audio.position = [ FL FR ] priority.session = 5000 card.profile.device = 7 "
            "device.id = " +
            said[0].substr(7) + " }'");
        said.clear();
        read_all();
        ASSERT_TRUE(until([&] { return named(outputs, "Card") != nullptr; }));
        id = named(outputs, "Card")->id;
    }
    void TearDown() override {
        card.stop();
        EXPECT_TRUE(until([&] { return !card.running(); }));
        AudioTest::TearDown();
    }

    AudioItem card_item() const { return named(outputs, "Card")->item; }
    void plug_in(const std::string &what, const std::string &description) {
        ASSERT_TRUE(card.write(what + "\n"));
        ASSERT_TRUE(until([&] { return card_item().detail == description; }));
    }

    std::vector<std::string> said;
    Process card;
    Audio::Id id = 0;
};

TEST_F(SoundCardTest, UsesTheVolumeOfTheSoundCard) {
    EXPECT_EQ(card_item().percent, 50);
    EXPECT_EQ(card_item().detail, "Speakers");
    EXPECT_EQ(card_item().icon, "audio-speakers");
    EXPECT_TRUE(card_item().bluetooth);
    EXPECT_FALSE(card_item().muted);

    ASSERT_TRUE(audio->set_volume(id, 42));
    EXPECT_EQ(audio->get(id)->percent, 42);
    ASSERT_TRUE(until([&] { return !said.empty(); }));
    EXPECT_EQ(said[0], "set speaker 40 40 on saved");
    EXPECT_TRUE(until([&] { return card_item().percent == 40; })) << "the card rounds";

    plug_in("headphones", "Headphones");
    EXPECT_EQ(card_item().percent, 100);
    EXPECT_EQ(card_item().icon, "audio-headphones");
    EXPECT_TRUE(card_item().muted);
    said.clear();
    ASSERT_TRUE(audio->set_volume(id, 50));
    ASSERT_TRUE(audio->set_muted(id, false));
    ASSERT_TRUE(until([&] { return !said.empty() && said.back().contains(" on "); }));
    EXPECT_EQ(said.back(), "set headphones 50 40 on saved");

    // Changes that come faster than answers replace each other.
    said.clear();
    for (int i = 0; i <= 100; ++i) {
        ASSERT_TRUE(audio->set_volume(id, i));
    }
    ASSERT_TRUE(until([&] { return !said.empty() && said.back().contains(" 100 "); }))
        << said.size() << " answers, the last one is " << (said.empty() ? "" : said.back());
    EXPECT_LE(said.size(), 2U);
}

// Someone turns the wheel while the headphones go in. Speakers are often much
// louder than what ears can take.
TEST_F(SoundCardTest, NeverGivesHeadphonesTheVolumeOfSpeakers) {
    plug_in("headphones", "Headphones");
    ASSERT_TRUE(audio->set_volume(id, 20));
    ASSERT_TRUE(until([&] { return !said.empty() && said.back().contains(" 20 "); }));
    plug_in("speakers", "Speakers");
    said.clear();
    ASSERT_TRUE(audio->set_volume(id, 80));
    ASSERT_TRUE(audio->set_muted(id, true));
    ASSERT_TRUE(until([&] { return !said.empty() && said.back().contains(" 80 "); }));

    ASSERT_TRUE(card.write("headphones\n"));
    const auto last = Loop::Clock::now() + 10s;
    while (audio->get(id)->detail != "Headphones") {
        ASSERT_LT(Loop::Clock::now(), last);
        ASSERT_TRUE(audio->change_volume(id, 5));
        loop->turn(20ms);
    }
    EXPECT_EQ(audio->get(id)->percent, 20);
    said.clear();
    ASSERT_TRUE(audio->change_volume(id, 5));
    EXPECT_EQ(audio->get(id)->percent, 25);
    const auto was_set = [&](std::string_view text) {
        return std::ranges::any_of(said, [&](const auto &line) { return line.contains(text); });
    };
    ASSERT_TRUE(until([&] { return was_set("set headphones"); }));
    run_for(500ms);
    EXPECT_EQ(audio->get(id)->percent, 25);
    for (const auto &line : said) {
        EXPECT_TRUE(!line.contains("set headphones") || line.contains(" 25 ")) << line;
    }
}

// What configs use: objects that stay while a device is there.
TEST_F(AudioTest, GivesConfigsObjects) {
    const auto module = api::Audio::create(*loop);
    auto *output = module->output();
    auto *input = module->input();
    std::vector<api::Sound *> outputs, inputs, playing;
    std::string shown;
    double percent = -1;
    bool muted = false;
    scope.add<Reader>([&] {
        outputs = module->outputs();
        inputs = module->inputs();
        playing = module->playing();
    });
    scope.add<Reader>([&] {
        shown = output->name();
        percent = output->percent().value_or(-1);
        muted = output->muted();
    });
    EXPECT_EQ(percent, -1);
    ASSERT_TRUE(until([&] { return outputs.size() == 2 && inputs.size() == 1 && percent >= 0; }));
    EXPECT_EQ(shown, "Desk Speakers");
    auto *speakers = outputs[0]->active() ? outputs[0] : outputs[1];
    auto *headphones = speakers == outputs[0] ? outputs[1] : outputs[0];
    EXPECT_EQ(speakers->name(), "Desk Speakers");
    EXPECT_EQ(speakers->id(), output->id());
    EXPECT_FALSE(headphones->active());
    EXPECT_TRUE(inputs[0]->active());
    EXPECT_TRUE(input->active());

    ASSERT_TRUE(output->set_percent(30));
    ASSERT_TRUE(output->change(5, 100));
    ASSERT_TRUE(output->set_muted(true));
    ASSERT_TRUE(until([&] { return percent == 35 && muted; }));
    EXPECT_EQ(speakers->percent(), 35);
    ASSERT_TRUE(headphones->set_percent(80));

    // The same object shows the other device after a switch.
    ASSERT_TRUE(headphones->activate());
    ASSERT_TRUE(until([&] { return shown == "Headphones"; }));
    EXPECT_EQ(percent, 80);
    EXPECT_FALSE(muted);
    EXPECT_TRUE(headphones->active());
    EXPECT_FALSE(speakers->active());

    // Programs come and go.
    const auto before = outputs;
    auto player = start("exec pw-cat --playback --raw --volume 0.5 /dev/zero");
    ASSERT_TRUE(until([&] { return playing.size() == 1; }));
    EXPECT_FALSE(playing[0]->active());
    EXPECT_FALSE(playing[0]->activate());
    const Object::Handle program(playing[0]);
    player.send_signal(SIGKILL);
    ASSERT_TRUE(until([&] { return playing.empty(); }));
    EXPECT_FALSE(program.get());
    EXPECT_EQ(outputs, before);
    scope.clear();
}

TEST_F(AudioTest, WorksWithoutReaders) {
    ASSERT_TRUE(audio->change_volume(Audio::default_output, -30));
    ASSERT_TRUE(audio->toggle_muted(Audio::default_output));
    ASSERT_TRUE(audio->set_volume(Audio::default_input, 60));
    EXPECT_TRUE(loaded());
    EXPECT_TRUE(until([&] {
        return run("wpctl get-volume @DEFAULT_AUDIO_SINK@") == "Volume: 0.70 [MUTED]\n" &&
               run("wpctl get-volume @DEFAULT_AUDIO_SOURCE@") == "Volume: 0.60\n";
    }));
    EXPECT_FALSE(audio->used());
    Reactor::stop_unused_services();
    EXPECT_FALSE(loaded());
}

TEST_F(AudioTest, SleepsWhenNothingHappens) {
    read_all();
    ASSERT_TRUE(until([&] { return all_ready(); }));
    ASSERT_TRUE(audio->set_volume(output, 50));
    run_for(1s);
    int wakeups = 0;
    const int before = runs;
    const auto hook = loop->on_prepare([&] { ++wakeups; });
    run_for(2s);
    EXPECT_EQ(wakeups, 1) << "only the start of the wait";
    EXPECT_EQ(runs, before);
}

TEST_F(AudioTest, StartsAndStopsAgainAndAgain) {
    const auto open_files = [] {
        return std::distance(std::filesystem::directory_iterator("/proc/self/fd"), {});
    };
    const auto before = open_files();
    for (int i = 0; i < 5; ++i) {
        read_all();
        ASSERT_TRUE(until([&] { return all_ready(); }));
        EXPECT_EQ(std::distance(std::filesystem::directory_iterator("/proc/self/task"), {}), 1)
            << "PipeWire needs no thread";
        scope.clear();
        Reactor::stop_unused_services();
        EXPECT_FALSE(loaded());
        ready = false;
    }
    EXPECT_EQ(open_files(), before);
}

} // namespace
} // namespace minnow
