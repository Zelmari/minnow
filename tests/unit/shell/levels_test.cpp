#include "api/audio.hpp"
#include "api/brightness.hpp"
#include "fixture.hpp"
#include "script/types.hpp"
#include "shell/shot.hpp"
#include "unit/script/examples.hpp"

#include <algorithm>
#include <cmath>

// The popups for volume and brightness in docs/example-configs.md, with pretended
// devices.
namespace minnow::shell {
namespace {

struct FakeSound final : api::Sound {
    std::int64_t id() override { return number; }
    std::string name() override { return "Speakers"; }
    std::string detail() override { return plugged_in; }
    std::string icon() override { return ""; }
    std::string app_id() override { return ""; }
    bool bluetooth() override { return false; }
    bool active() override { return true; }
    std::optional<double> percent() override { return volume; }
    Result<void> set_percent(double value) override {
        volume = value;
        changed(percent_field);
        return {};
    }
    bool muted() override { return silent; }
    Result<void> set_muted(bool value) override {
        silent = value;
        changed(muted_field);
        return {};
    }
    Result<void> change(double percent, double most) override {
        return set_percent(std::clamp(volume.value_or(0) + percent, 0.0, most));
    }
    Result<void> activate() override { return {}; }
    // Another device takes its place.
    void replace(int id, std::optional<double> percent, bool mute = false) {
        number = id;
        volume = percent;
        silent = mute;
        for (const auto field : {id_field, percent_field, muted_field}) {
            changed(field);
        }
    }

    std::int64_t number = 0;
    std::string plugged_in;
    std::optional<double> volume;
    bool silent = false;
};

struct FakeAudio final : api::Audio {
    bool available() override { return true; }
    api::Sound *output() override { return &speakers; }
    api::Sound *input() override { return &microphone; }
    std::vector<api::Sound *> outputs() override { return {&speakers}; }
    std::vector<api::Sound *> inputs() override { return {&microphone}; }
    std::vector<api::Sound *> playing() override { return {}; }
    std::vector<api::Sound *> recording() override { return {}; }
    void start() override {}
    void stop() noexcept override {}

    FakeSound speakers, microphone;
};

struct FakeBrightness final : api::Brightness {
    bool available() override { return light.has_value(); }
    std::optional<double> percent() override { return light; }
    Result<void> set_percent(double value) override {
        light = std::clamp(value, 0.0, 100.0);
        changed(percent_field);
        return {};
    }
    std::optional<double> keyboard_percent() override { return keys; }
    Result<void> set_keyboard_percent(double value) override {
        keys = value;
        changed(keyboard_percent_field);
        return {};
    }
    Result<void> change(double percent) override { return set_percent(*light + percent); }
    Result<void> change_keyboard(double percent) override {
        return set_keyboard_percent(*keys + percent);
    }
    void start() override {}
    void stop() noexcept override {}

    std::optional<double> light = 60, keys = 0;
};

const std::string &example() {
    const auto found = std::ranges::find_if(script::examples(), [](const auto &example) {
        return example.place.starts_with("docs/example-configs.md") &&
               example.code.contains("id = \"levels\"");
    });
    if (found == script::examples().end()) {
        throw std::runtime_error("the example config is gone");
    }
    return found->code;
}

std::string replaced(std::string text, std::string_view from, std::string_view to) {
    const auto at = text.find(from);
    if (at == std::string::npos) {
        throw std::runtime_error("the example config has no " + std::string(from));
    }
    return text.replace(at, from.size(), to);
}

// The example config with other times, and a command that tells how often it appeared.
std::string popup(std::string_view seconds = "20", std::string_view settle = "0.05") {
    auto text = replaced(example(), "seconds = 1.5", "seconds = " + std::string(seconds));
    text = replaced(text, "settle = 1,", "settle = " + std::string(settle) + ",");
    return replaced(text, "ui.panel(look.window)", R"(
        local times = 0
        look.window.on_open = function() times = times + 1 end
        minnow.command("times", function() return tostring(times) end)
        ui.panel(look.window))");
}

class LevelsTest : public ShellTest {
  protected:
    LevelsTest() { program = MINNOW; }
    void TearDown() override {
        if (shell) {
            settle();
        }
        shell.reset();
        // Not every computer has these icons.
        std::erase_if(messages, [](const auto &message) {
            return message.starts_with("Could not show ") && message.contains("-symbolic");
        });
        ShellTest::TearDown();
    }

    void provide(script::Modules &modules) override {
        modules.provide(script::Audio_type, [this] {
            auto created = std::make_unique<FakeAudio>();
            audio = created.get();
            audio->speakers.replace(1, 40);
            audio->microphone.replace(2, 70);
            return created;
        });
        modules.provide(script::Brightness_type, [this] {
            auto created = std::make_unique<FakeBrightness>();
            brightness = created.get();
            return created;
        });
    }

    void wait(Loop::Duration time) {
        const auto end = Loop::Clock::now() + time;
        while (Loop::Clock::now() < end) {
            loop->turn(std::chrono::ceil<std::chrono::milliseconds>(end - Loop::Clock::now()));
        }
        settle();
    }
    // Starts it and waits until changes count.
    void start_settled(const std::string &config = popup()) {
        start(config);
        wait(200ms);
    }
    bool shown() const { return !windows("minnow-levels").empty(); }
    bool shows(std::string_view text) const {
        const auto &all = shell->config()->windows().shown();
        return !all.empty() &&
               all.front().view.scene()->tree().dump().contains("\"" + std::string(text) + "\"");
    }
    std::string times() { return command("times"); }

    FakeAudio *audio = nullptr;
    FakeBrightness *brightness = nullptr;
};

TEST_F(LevelsTest, AppearsForEachKindOfChange) {
    start_settled();
    EXPECT_FALSE(shown());
    static_cast<void>(audio->speakers.set_percent(45));
    until([this] { return shown() && shows("45%"); });
    EXPECT_TRUE(shows("audio-volume-medium-symbolic"));
    static_cast<void>(audio->speakers.set_muted(true));
    until([this] { return shows("Muted"); });
    EXPECT_TRUE(shows("audio-volume-muted-symbolic"));
    static_cast<void>(audio->microphone.set_muted(true));
    until([this] { return shows("microphone-sensitivity-muted-symbolic"); });
    static_cast<void>(brightness->set_percent(65));
    until([this] { return shows("65%"); });
    EXPECT_TRUE(shows("display-brightness-symbolic"));
    static_cast<void>(brightness->set_keyboard_percent(50));
    until([this] { return shows("50%"); });
    EXPECT_TRUE(shows("keyboard-brightness-symbolic"));
    static_cast<void>(audio->speakers.set_muted(false));
    static_cast<void>(audio->speakers.set_percent(130));
    until([this] { return shows("130%"); });
    EXPECT_TRUE(shows("audio-volume-high-symbolic"));
    EXPECT_EQ(times(), "1") << "it is always the same popup";
}

TEST_F(LevelsTest, LeavesFocusAndClicksAlone) {
    start_settled();
    static_cast<void>(audio->speakers.set_percent(45));
    until([this] { return shown() && window("minnow-levels").mapped; });
    const auto &popup = window("minnow-levels");
    EXPECT_EQ(popup.input, std::vector<test::Area>()) << "clicks go through it";
    EXPECT_EQ(popup.layer.keyboard, 0U);
    EXPECT_EQ(popup.layer.layer, 2U) << "behind fullscreen windows";
}

TEST_F(LevelsTest, StaysForAWhileAfterTheLastChange) {
    start_settled(popup("0.5"));
    static_cast<void>(audio->speakers.set_percent(45));
    until([this] { return shown(); });
    wait(300ms);
    const auto last = Loop::Clock::now();
    static_cast<void>(audio->speakers.set_percent(50));
    until([this] { return !shown(); });
    EXPECT_GE(Loop::Clock::now() - last, 500ms);
}

TEST_F(LevelsTest, StaysAwayWhenOnlyTheDeviceChanges) {
    start(popup("20", "1000"));
    // PipeWire answers, and the volume from last time comes back.
    audio->speakers.replace(0, std::nullopt);
    settle();
    audio->speakers.replace(1, 100);
    settle();
    static_cast<void>(audio->speakers.set_percent(35));
    settle();
    EXPECT_FALSE(shown());
}

TEST_F(LevelsTest, StaysAwayForAnotherDevice) {
    start_settled();
    audio->speakers.replace(5, 80, true);
    settle();
    audio->speakers.plugged_in = "Headphones";
    audio->speakers.volume = 30;
    audio->speakers.changed(api::Sound::detail_field);
    audio->speakers.changed(api::Sound::percent_field);
    settle();
    audio->speakers.replace(0, std::nullopt);
    settle();
    EXPECT_FALSE(shown());
    audio->speakers.replace(6, 80);
    wait(200ms);
    EXPECT_FALSE(shown());
    static_cast<void>(audio->speakers.set_percent(85));
    until([this] { return shown(); });
    EXPECT_EQ(times(), "1");
}

TEST_F(LevelsTest, AReloadShowsNothing) {
    start_settled();
    static_cast<void>(audio->speakers.set_percent(45));
    until([this] { return shown(); });
    const auto reload = [this] {
        std::optional<bool> worked;
        shell->reload([&](bool result) { worked = result; });
        until([&] { return worked.has_value(); });
        EXPECT_TRUE(*worked);
    };
    reload();
    until([this] { return !shown(); });
    reload();
    wait(200ms);
    EXPECT_FALSE(shown());
    EXPECT_EQ(times(), "0");
    static_cast<void>(audio->speakers.set_percent(50));
    until([this] { return shown(); });
}

TEST_F(LevelsTest, KeysShowItAlsoIfNothingChanges) {
    start_settled();
    static_cast<void>(audio->speakers.set_percent(98));
    until([this] { return shown(); });
    const std::vector<std::pair<const char *, const char *>> keys{
        {"louder", "100%"}, {"louder", "100%"},           {"quieter", "95%"},  {"mute", "Muted"},
        {"mute", "95%"},    {"mute-microphone", "Muted"}, {"brighter", "65%"}, {"darker", "60%"}};
    for (const auto &[key, text] : keys) {
        command(key);
        until([&] { return shows(text); });
    }
}

TEST_F(LevelsTest, AKeyAtTheLoudestOpensIt) {
    start_settled();
    audio->speakers.replace(3, 100);
    wait(200ms);
    EXPECT_FALSE(shown());
    command("louder");
    until([this] { return shown() && shows("100%"); });
}

TEST_F(LevelsTest, OnlyShowsWhatTheConfigWants) {
    start_settled(replaced(popup(), "volume = true, microphone = true",
                           "volume = false, microphone = false"));
    EXPECT_FALSE(audio) << "sound is not even followed";
    command("louder");
    EXPECT_FALSE(shown());
    static_cast<void>(brightness->set_percent(10));
    until([this] { return shown(); });
}

TEST_F(LevelsTest, NothingRunsWhileItIsClosed) {
    start_settled(popup("0.1"));
    static_cast<void>(audio->speakers.set_percent(45));
    until([this] { return shown(); });
    until([this] { return !shown(); });
    EXPECT_EQ(compositor->window_count(), 0U);
    // Memory is given back in the first seconds.
    int wakeups = 0;
    const auto hook = loop->on_prepare([&] { ++wakeups; });
    until([&] {
        wakeups = 0;
        const auto end = Loop::Clock::now() + 2s;
        while (Loop::Clock::now() < end) {
            loop->turn(std::chrono::ceil<std::chrono::milliseconds>(end - Loop::Clock::now()));
        }
        return wakeups <= 1;
    });
}

TEST_F(LevelsTest, CanBeDrawnWithoutADesktop) {
    write(example());
    const auto shot = take_shot(*loop, {.config = {.folder = folder.string()},
                                        .images = {.helper = MINNOW_IMAGE},
                                        .window = "levels"});
    ASSERT_TRUE(shot) << shot.error().message;
    EXPECT_FALSE(std::ranges::contains(shot->problems, script::Problem::Severity::error,
                                       &script::Problem::severity));
    EXPECT_GT(shot->width, 250);
    EXPECT_TRUE(std::ranges::contains(shot->pixels, 0xff89b4fa)) << "the filled part of the bar";
}

} // namespace
} // namespace minnow::shell
