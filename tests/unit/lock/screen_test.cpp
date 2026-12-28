#include "screen_fixture.hpp"

#include <filesystem>
#include <fstream>
#include <unistd.h>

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
        bool paused = false;
    };
    explicit CuriousLook(Seen &seen) : seen_(seen) {}

    std::unique_ptr<View> show(ui::Node &root, const wayland::Monitor &) override {
        struct Counted final : View {
            explicit Counted(Seen &its) : seen(its) { ++seen.views; }
            ~Counted() override { --seen.views; }
            Counted(const Counted &) = delete;
            Counted &operator=(const Counted &) = delete;
            void pause() override { seen.paused = true; }
            void resume() override { seen.paused = false; }
            Seen &seen;
        };
        seen_.context = &root.context();
        root.set(Prop::tooltip, Value::text("Look here"));
        auto entry = root.context().create(Type::entry);
        entry->set(Prop::width, Value::number(300));
        entry->set(Prop::password, Value::boolean(false));
        entry->set(Prop::tooltip, Value::text("Look here"));
        seen_.entry = root.append(std::move(entry))->handle();
        return std::make_unique<Counted>(seen_);
    }
    void update(const Status &status) override { seen_.statuses.push_back(status); }

  private:
    Seen &seen_;
};

class CuriousTest : public ScreenTest {
  protected:
    void SetUp() override {
        ScreenTest::SetUp();
        look = [this](shell::Toolkit &) { return std::make_unique<CuriousLook>(seen); };
    }
    void TearDown() override {
        ScreenTest::TearDown();
        EXPECT_EQ(seen.views, 0);
    }
    CuriousLook::Seen seen;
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

// A look without a background, and with a color that lets half of the desktop through.
TEST_F(ScreenTest, NobodySeesTheDesktopThroughIt) {
    class Glass final : public Look {
      public:
        std::unique_ptr<View> show(ui::Node &root, const wayland::Monitor &) override {
            auto box = root.context().create(Type::box);
            box->set(Prop::width, Value::number(100));
            box->set(Prop::height, Value::number(100));
            box->set(Prop::background, Value::color({.red = 255, .alpha = 128}));
            box_ = root.append(std::move(box))->handle();
            context_ = &root.context();
            return std::make_unique<View>();
        }
        void update(const Status &status) override {
            if (auto *box = context_ != nullptr ? context_->find(box_) : nullptr) {
                box->set(Prop::opacity, Value::number(status.typed > 0 ? 0.5 : 1));
            }
        }

      private:
        ui::Context *context_ = nullptr;
        ui::Handle box_{};
    };
    look = [](shell::Toolkit &) { return std::make_unique<Glass>(); };
    lock();
    auto &surface = *compositor.window();
    const auto opaque = [&] {
        for (int y = 0; y < surface.pixels.height; y += 7) {
            for (int x = 0; x < surface.pixels.width; x += 7) {
                if (surface.pixel(x, y) >> 24 != 0xff) {
                    return false;
                }
            }
        }
        return true;
    };
    EXPECT_TRUE(opaque());
    const auto before = surface.painted;
    type({KEY_A});
    until([&] { return surface.painted > before; });
    EXPECT_TRUE(opaque());
}

// Making the look can take long, and the desktop must not be visible until then.
TEST_F(ScreenTest, AsksForTheLockBeforeItMakesTheLook) {
    bool asked = false;
    look = [&](shell::Toolkit &) {
        compositor.read_requests();
        asked = compositor.lock.resource != nullptr;
        return nullptr;
    };
    lock();
    EXPECT_TRUE(asked);
}

// Some compositors say so before they have drawn anything.
TEST_F(ScreenTest, WaitsUntilTheDesktopIsReallyGone) {
    compositor.hold_frames = true;
    start();
    until([&] { return shown() == 1; });
    compositor.lock.locked = true;
    ext_session_lock_v1_send_locked(compositor.lock.resource);
    settle();
    EXPECT_EQ(locked, 0);
    compositor.finish_frames();
    until([&] { return locked == 1; });
    compositor.finish_frames();
}

TEST_F(ScreenTest, DoesNotWaitForeverForAMonitorThatIsOff) {
    compositor.hold_frames = true;
    start();
    until([&] { return shown() == 1; });
    compositor.lock.locked = true;
    ext_session_lock_v1_send_locked(compositor.lock.resource);
    const auto since = Loop::Clock::now();
    until([&] { return locked == 1; });
    EXPECT_GE(Loop::Clock::now() - since, 1900ms);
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

TEST_F(CuriousTest, OnlyEverSeesDots) {
    lock();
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

TEST_F(CuriousTest, CanBeReplaced) {
    lock();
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

// It may be the reason, for example with files that it has never closed.
TEST_F(CuriousTest, IsReplacedWhenNothingCanBeChecked) {
    auth = "/nowhere/minnow-auth";
    lock();
    type({KEY_A, KEY_ENTER});
    until([&] { return seen.views == 0; });
    EXPECT_FALSE(ended);
}

// Pauses while its monitor is off, and comes back with it.
TEST_F(CuriousTest, RestsWhileNobodyCanSeeIt) {
    lock();
    EXPECT_FALSE(seen.paused);
    compositor.hold_frames = true;
    type({KEY_A});
    type({KEY_B}); // This one waits for a frame.
    until([&] { return seen.paused; });
    type({KEY_C});
    EXPECT_TRUE(seen.paused);
    compositor.finish_frames();
    until([&] { return !seen.paused; });
    compositor.hold_frames = false;
    compositor.finish_frames();
    type({KEY_ENTER});
    until([&] { return ended.has_value(); });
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
