#include "lock/screen.hpp"

#include "ext-session-lock-v1-server.h"
#include "fixture.hpp"
#include "support/compositor.hpp"

#include <algorithm>
#include <csignal>
#include <filesystem>
#include <fstream>
#include <linux/input-event-codes.h>
#include <optional>
#include <string>
#include <unistd.h>
#include <vector>
#include <wayland-server-protocol.h>
#include <xkbcommon/xkbcommon.h>

namespace minnow::lock {
namespace {

using ui::Prop;
using ui::Type;
using ui::Value;

// A look that tries to do what it must not.
class CuriousLook final : public Look {
  public:
    struct Seen {
        ui::Context *context = nullptr;
        ui::Handle entry{};
        std::vector<Status> statuses{};
        int views = 0;
    };
    explicit CuriousLook(Seen &seen) : seen_(seen) {}

    std::unique_ptr<View> show(ui::Node &root, const wayland::Monitor &) override {
        struct Counted final : View {
            explicit Counted(int &count) : count(count) { ++count; }
            ~Counted() override { --count; }
            Counted(const Counted &) = delete;
            Counted &operator=(const Counted &) = delete;
            int &count;
        };
        seen_.context = &root.context();
        root.set(Prop::tooltip, Value::text("Look here"));
        auto entry = root.context().create(Type::entry);
        entry->set(Prop::width, Value::number(300));
        entry->set(Prop::password, Value::boolean(false));
        entry->set(Prop::tooltip, Value::text("Look here"));
        seen_.entry = root.append(std::move(entry))->handle();
        return std::make_unique<Counted>(seen_.views);
    }
    void update(const Status &status) override { seen_.statuses.push_back(status); }

  private:
    Seen &seen_;
};

class ScreenTest : public LoopTest {
  protected:
    void SetUp() override {
        std::signal(SIGPIPE, SIG_IGN);
        play("hPassword: |read|expect abc|y|exit 0");
        seat().keymap = american();
    }
    void TearDown() override {
        screen.reset();
        connection.reset();
        EXPECT_EQ(compositor.faults, std::vector<std::string>());
        EXPECT_EQ(seen.views, 0);
    }

    static std::string american() {
        const xkb_rule_names names{.rules = "evdev",
                                   .model = "pc105",
                                   .layout = "us",
                                   .variant = nullptr,
                                   .options = nullptr};
        auto *context = xkb_context_new(XKB_CONTEXT_NO_FLAGS);
        auto *keymap = xkb_keymap_new_from_names(context, &names, XKB_KEYMAP_COMPILE_NO_FLAGS);
        char *text = xkb_keymap_get_as_string(keymap, XKB_KEYMAP_FORMAT_TEXT_V1);
        std::string result = text;
        std::free(text); // NOLINT(cppcoreguidelines-no-malloc)
        xkb_keymap_unref(keymap);
        xkb_context_unref(context);
        return result;
    }
    test::Seat &seat() { return *compositor.seats.at(0); }

    // Asks for the lock. The compositor has not granted it yet.
    void start(bool curious = false) {
        auto connected = wayland::Connection::connect(*loop, compositor.connect());
        ASSERT_TRUE(connected);
        connection = std::move(*connected);
        Screen::Options options{
            .auth_program = MINNOW_FAKE,
            .locked = [this] { ++locked; },
            .ended =
                [this](Screen::End end) {
                    ended = end;
                    unlocked_at_end = compositor.lock.unlocked;
                },
            .problem = [this](const Error &error) { problems.push_back(error.message); }};
        if (curious) {
            options.look = [this](ui::Context &) { return std::make_unique<CuriousLook>(seen); };
        }
        screen = std::make_unique<Screen>(*connection, std::move(options));
    }
    void lock(bool curious = false) {
        start(curious);
        until([&] { return shown() == compositor.outputs.size(); });
        compositor.lock.locked = true;
        ext_session_lock_v1_send_locked(compositor.lock.resource);
        until([&] { return locked > 0; });
        seat().focus(*compositor.window());
        seat().modifiers(0);
        settle();
    }
    // Lock windows with something on them.
    std::size_t shown() const {
        return static_cast<std::size_t>(
            std::ranges::count_if(compositor.surfaces, [](const auto &item) {
                return item->role == test::Surface::Role::lock && item->mapped;
            }));
    }
    void settle() {
        for (int i = 0; i < 5; ++i) {
            bool done = false;
            connection->after_sync([&] { done = true; });
            until([&] { return done || ended == Screen::End::lost; });
        }
    }
    void pass(Loop::Duration time) {
        const auto end = Loop::Clock::now() + time;
        while (Loop::Clock::now() < end) {
            loop->turn(5ms);
        }
    }
    void type(const std::vector<std::uint32_t> &keys) {
        for (const auto key : keys) {
            seat().key(key, true);
            seat().key(key, false);
        }
        settle();
    }

    test::Compositor compositor{*loop};
    std::unique_ptr<wayland::Connection> connection;
    std::unique_ptr<Screen> screen;
    CuriousLook::Seen seen;
    int locked = 0;
    std::optional<Screen::End> ended;
    bool unlocked_at_end = false;
    std::vector<std::string> problems;
};

TEST_F(ScreenTest, EndsAfterTheCompositorHasHeardOfIt) {
    compositor.add_output({.compositor = compositor, .name = "TEST-2", .x = 1920});
    lock();
    EXPECT_EQ(shown(), 2U);
    type({KEY_A, KEY_B, KEY_C});
    EXPECT_FALSE(compositor.lock.unlocked);
    type({KEY_ENTER});
    until([&] { return ended.has_value(); });
    EXPECT_EQ(ended, Screen::End::unlocked);
    EXPECT_TRUE(unlocked_at_end);
    EXPECT_FALSE(compositor.lock.locked);
    EXPECT_EQ(locked, 1);
}

TEST_F(ScreenTest, SaysWhenTheCompositorRefuses) {
    compositor.allow_lock = false;
    start();
    until([&] { return ended.has_value(); });
    EXPECT_EQ(ended, Screen::End::refused);
    EXPECT_EQ(locked, 0);
}

TEST_F(ScreenTest, SaysWhenTheConnectionEnds) {
    lock();
    type({KEY_A});
    compositor.die();
    until([&] { return ended.has_value(); });
    EXPECT_EQ(ended, Screen::End::lost);
    EXPECT_EQ(problems.size(), 1U);
}

TEST_F(ScreenTest, GetsTheKeyboardBack) {
    lock();
    const auto *before = compositor.window();
    // Long enough to be sure that nobody else has it.
    seat().unfocus(*compositor.window());
    pass(200ms);
    EXPECT_EQ(compositor.window(), before);
    seat().focus(*compositor.window());
    pass(700ms);
    EXPECT_EQ(compositor.window(), before);

    // A new window is a reason for the compositor to give it the keyboard.
    seat().unfocus(*compositor.window());
    const int frames = compositor.window()->painted;
    until([&] { return compositor.window_count() == 1 && compositor.window()->painted < frames; });
    until([&] { return shown() == 1; });
    seat().focus(*compositor.window());
    type({KEY_A, KEY_B, KEY_C, KEY_ENTER});
    until([&] { return ended.has_value(); });
    EXPECT_EQ(ended, Screen::End::unlocked);
}

TEST_F(ScreenTest, WaitsForAKeyboardWithoutDoingAnything) {
    lock();
    seat().set_capabilities(WL_SEAT_CAPABILITY_POINTER);
    settle();
    const auto painted = compositor.window()->painted;
    pass(1200ms);
    EXPECT_LE(compositor.window()->painted, painted + 1) << "only a clock may change";
    seat().set_capabilities(WL_SEAT_CAPABILITY_KEYBOARD);
    settle();
    seat().focus(*compositor.window());
    type({KEY_A, KEY_B, KEY_C, KEY_ENTER});
    until([&] { return ended.has_value(); });
    EXPECT_EQ(ended, Screen::End::unlocked);
}

TEST_F(ScreenTest, ALookOnlyEverSeesDots) {
    lock(true);
    type({KEY_A, KEY_B, KEY_C});
    until([&] { return !seen.statuses.empty() && seen.statuses.back().typed == 3; });
    settle();
    const auto text = [&] {
        const auto dots = seen.context->find(seen.entry)->secret();
        return std::string(dots.begin(), dots.end());
    };
    EXPECT_EQ(text(), "***");
    EXPECT_TRUE(seen.context->find(seen.entry)->get(Prop::password).boolean());

    // The mouse opens nothing, neither a menu nor a tooltip.
    seat().enter(*compositor.window(), 10, 10);
    for (const auto button : {BTN_LEFT, BTN_RIGHT, BTN_MIDDLE}) {
        seat().button(button, true);
        seat().button(button, false);
        seat().frame();
    }
    seat().motion(20, 12);
    seat().frame();
    pass(1200ms);
    EXPECT_TRUE(std::ranges::all_of(compositor.surfaces, [](const auto &item) {
        return item->role == test::Surface::Role::lock || item->role == test::Surface::Role::none;
    }));
    EXPECT_TRUE(seat().cursor_hidden);
    EXPECT_EQ(text(), "***");
    type({KEY_ENTER});
    until([&] { return ended.has_value(); });
    EXPECT_EQ(ended, Screen::End::unlocked);
}

TEST_F(ScreenTest, ReplacesABrokenLook) {
    lock(true);
    EXPECT_EQ(seen.views, 1);
    type({KEY_A});
    const auto painted = compositor.window()->painted;
    screen->use_built_in_look();
    screen->use_built_in_look();
    until([&] { return seen.views == 0 && compositor.window()->painted > painted; });
    type({KEY_B, KEY_C, KEY_ENTER});
    until([&] { return ended.has_value(); });
    EXPECT_EQ(ended, Screen::End::unlocked);
}

TEST_F(ScreenTest, WorksWithoutFonts) {
    const auto config = std::filesystem::temp_directory_path() /
                        ("minnow-no-fonts-" + std::to_string(getpid()) + ".conf");
    std::ofstream(config) << "<?xml version=\"1.0\"?><fontconfig></fontconfig>";
    setenv("FONTCONFIG_FILE", config.c_str(), 1);
    lock();
    unsetenv("FONTCONFIG_FILE");
    std::filesystem::remove(config);
    EXPECT_EQ(problems.size(), 1U);
    const auto color = [&] { return compositor.window()->content.at(0); };
    const auto empty = color();
    type({KEY_X});
    const auto typed = color();
    EXPECT_NE(typed, empty) << "something says that keys arrive";
    type({KEY_ENTER});
    until([&] { return color() != typed && color() != empty; });
    type({KEY_A, KEY_B, KEY_C, KEY_ENTER});
    until([&] { return ended.has_value(); });
    EXPECT_EQ(ended, Screen::End::unlocked);
}

} // namespace
} // namespace minnow::lock
