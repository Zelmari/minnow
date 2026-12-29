// Still pictures of the windows of other programs, in windows of a config.
#include "shell/window_pictures.hpp"

#include "fixture.hpp"

namespace minnow::shell {
namespace {

using Fault = test::Program::Fault;

class WindowPicturesTest : public ShellTest {
  protected:
    // Pictures of these windows side by side in a bar, each 40 by 20 pixels, and red
    // where there is none.
    static std::string bar(const std::string &names, const std::string &options = "",
                           const std::string &defaults = "") {
        return R"(
local minnow = require("minnow")
local ui = require("minnow.ui")
local state = minnow.state { on = true, width = 40, height = 20, names = {)" +
               names + R"(} }
minnow.command("on", function() state.on = true end)
minnow.command("off", function() state.on = false end)
minnow.command("width", function(width) state.width = tonumber(width) end)
minnow.command("height", function(height) state.height = tonumber(height) end)
minnow.command("only", function(name) state.names = { name } end)
)" + defaults + R"(
ui.bar { id = "a", height = 100, content = function()
  return ui.row { align = "start", visible = function() return state.on end,
    ui.each { items = function() return state.names end, function(name)
      return ui.image { source = "picture:" .. name, shrink = 0,
        width = function() return state.width end, height = function() return state.height end,
        fallback = { background = "#ff0000" }, )" +
               options + R"( }
    end } }
end })";
    }
    test::Surface &a() const { return window("minnow-a"); }
    test::Program &add(const std::string &name, std::uint32_t color, test::Size size = {80, 40}) {
        return compositor->add_program({.identifier = name, .size = size, .color = color});
    }
    const WindowPictures &pictures() const { return *shell->screen().toolkit().pictures.windows(); }
    // In steps, because a timer may start another one.
    void pass(Loop::Duration time) {
        for (int i = 0; i < 20; ++i) {
            loop->skip(time / 20);
            settle();
        }
    }
    void expect_quiet() const {
        const auto now = Loop::Clock::now();
        loop->turn(200ms);
        EXPECT_GE(Loop::Clock::now() - now, 190ms) << "something woke up";
    }
};

TEST_F(WindowPicturesTest, ShowsAPictureAndNothingRunsAfterwards) {
    auto &mail = compositor->add_program(
        {.identifier = "mail", .size = {80, 40}, .color = green, .right = blue});
    start(bar("'mail'"));
    until([&] { return a().pixel(5, 10) == green; });
    EXPECT_EQ(a().pixel(35, 10), blue);
    settle();
    EXPECT_EQ(mail.captures, 1);
    EXPECT_EQ(pictures().bytes(), 40U * 20 * 4);
    EXPECT_EQ(compositor->running_captures(), 0U);
    EXPECT_EQ(shell->screen().graphics(), nullptr) << "it needs no graphics driver";
    // What the window does later is of no interest.
    const int commits = a().commits;
    compositor->change_program(mail, red, {80, 40});
    settle();
    expect_quiet();
    pass(1h);
    EXPECT_EQ(mail.captures, 1);
    EXPECT_EQ(a().commits, commits);
}

TEST_F(WindowPicturesTest, ColorsStayInEveryFormat) {
    const std::vector<std::uint32_t> formats{WL_SHM_FORMAT_ABGR8888, WL_SHM_FORMAT_XRGB8888,
                                             WL_SHM_FORMAT_XBGR8888};
    std::string names;
    for (std::size_t i = 0; i < formats.size(); ++i) {
        auto &program = compositor->add_program({.identifier = "w" + std::to_string(i),
                                                 .size = {80, 40},
                                                 .color = green,
                                                 .right = blue});
        program.shm_formats = {formats[i]};
        names += "'w" + std::to_string(i) + "',";
    }
    start(bar(names));
    for (int i = 0; i < 3; ++i) {
        until([&] { return a().pixel(i * 40 + 5, 10) == green; });
        EXPECT_EQ(a().pixel(i * 40 + 35, 10), blue);
    }
}

TEST_F(WindowPicturesTest, HiddenPicturesAreFreed) {
    auto &mail = add("mail", green);
    start(bar("'mail'", "refresh_every = 5"));
    until([&] { return a().pixel(5, 10) == green; });
    EXPECT_EQ(compositor->program_lists(), 1U);
    command("off");
    settle();
    EXPECT_EQ(pictures().bytes(), 0U);
    EXPECT_EQ(compositor->program_lists(), 0U) << "it still hears about every window";
    const int captures = mail.captures;
    pass(1min);
    EXPECT_EQ(mail.captures, captures);
    // The next time it is a new one.
    compositor->change_program(mail, blue, {80, 40});
    command("on");
    until([&] { return a().pixel(5, 10) == blue; });
}

TEST_F(WindowPicturesTest, NothingIsBoundWithoutAPicture) {
    add("mail", green);
    start(bar(""));
    EXPECT_EQ(shell->screen().toolkit().pictures.windows(), nullptr);
    EXPECT_EQ(compositor->program_lists(), 0U);
}

TEST_F(WindowPicturesTest, ManyWindowsTakeTurns) {
    std::string names;
    std::vector<test::Program *> programs;
    for (int i = 0; i < 30; ++i) {
        const auto name = "w" + std::to_string(i);
        names += "'" + name + "',";
        programs.push_back(&add(name, 0xff000000U + static_cast<std::uint32_t>(i) + 1));
        programs.back()->fault = Fault::silent;
    }
    start(bar(names, "", "ui.defaults { window_pictures = { at_once = 3, patience = 1000 } }"));
    until([&] { return compositor->running_captures() == 3; });
    settle();
    EXPECT_EQ(compositor->running_captures(), 3U);
    EXPECT_EQ(programs[0]->asked, 1);
    EXPECT_EQ(programs[2]->asked, 1);
    EXPECT_EQ(programs[3]->asked, 0);
    std::size_t most = 0;
    for (auto *program : programs) {
        most = std::max(most, compositor->running_captures());
        compositor->change_program(*program, program->color, program->size);
        settle();
    }
    for (int i = 0; i < 30; ++i) {
        EXPECT_EQ(a().pixel(i * 40 + 20, 10), programs[static_cast<std::size_t>(i)]->color);
        EXPECT_EQ(programs[static_cast<std::size_t>(i)]->captures, 1);
    }
    EXPECT_LE(most, 3U);
    EXPECT_EQ(compositor->running_captures(), 0U);
}

TEST_F(WindowPicturesTest, TheMemoryHasALimit) {
    std::string names;
    for (int i = 0; i < 10; ++i) {
        names += "'w" + std::to_string(i) + "',";
        add("w" + std::to_string(i), green, {1000, 1000});
    }
    expected = {"Pictures of windows need more memory than 'memory' of window_pictures in "
                "ui.defaults allows, so some are left out"};
    // Each one has 90 by 90 pixels, which is a bit less than 32 KiB.
    start(bar(names, "",
              "ui.defaults { window_pictures = { memory = 0.1 } }\n"
              "state.width = 100 state.height = 90"));
    until([&] { return a().pixel(950, 50) == red; });
    EXPECT_EQ(pictures().bytes(), 3U * 90 * 90 * 4);
    EXPECT_EQ(a().pixel(50, 50), green);
    EXPECT_EQ(a().pixel(350, 50), red);
    // Smaller ones fit.
    command("width", "40");
    command("height", "20");
    command("off");
    command("on");
    until([&] { return a().pixel(9 * 40 + 20, 10) == green; });
}

TEST_F(WindowPicturesTest, LargeWindowsWaitForMemory) {
    std::string names;
    std::vector<test::Program *> programs;
    for (int i = 0; i < 4; ++i) {
        names += "'w" + std::to_string(i) + "',";
        programs.push_back(&add("w" + std::to_string(i), green, {1000, 1000}));
        programs.back()->fault = Fault::silent;
    }
    // Each one needs almost 4 MiB until it is made small.
    start(bar(names, "",
              "ui.defaults { window_pictures = { memory = 5, at_once = 4, patience = 1000 } }"));
    until([&] { return compositor->running_captures() == 4; });
    for (int round = 0; round < 4; ++round) {
        settle();
        std::vector<test::Program *> taking;
        for (auto *program : programs) {
            if (program->asked > 0 && program->captures == 0) {
                taking.push_back(program);
            }
        }
        ASSERT_EQ(taking.size(), 1U) << round;
        compositor->change_program(*taking[0], green, {1000, 1000});
        until([&] { return taking[0]->captures == 1; });
    }
    until([&] { return a().pixel(3 * 40 + 20, 10) == green; });
    EXPECT_EQ(compositor->running_captures(), 0U);
}

TEST_F(WindowPicturesTest, AWindowThatDoesNotAnswerHasNoPicture) {
    auto &mail = add("mail", green);
    mail.fault = Fault::silent;
    mail.always = true;
    start(bar("'mail'", "refresh_every = 5"));
    expected = {"No picture of window mail. It did not answer within 'patience' of "
                "window_pictures"};
    settle();
    EXPECT_NE(a().pixel(5, 10), red) << "too early";
    loop->skip(2s);
    until([&] { return a().pixel(5, 10) == red; });
    EXPECT_EQ(compositor->running_captures(), 0U);
    // The same problem again is not logged again.
    pass(5s);
    EXPECT_EQ(mail.asked, 2);
    pass(3s);
    EXPECT_EQ(compositor->running_captures(), 0U);
    EXPECT_EQ(messages, expected);
    // It gets another chance.
    mail.always = false;
    mail.fault = Fault::none;
    pass(5s);
    until([&] { return a().pixel(5, 10) == green; });
}

TEST_F(WindowPicturesTest, WhatIsRefusedOrUnknownFallsBack) {
    auto &secret = add("secret", green);
    secret.fault = Fault::unknown;
    secret.always = true;
    auto &turned = add("turned", green);
    turned.transform = WL_OUTPUT_TRANSFORM_90;
    // A window that is not there is no problem: it may have closed.
    expected = {
        "No picture of window secret. The compositor could not take a picture of the window",
        "No picture of window turned. The compositor sent it turned"};
    start(bar("'secret', 'turned', 'nobody', ''"));
    settle();
    for (const int x : {20, 60, 100, 140}) {
        EXPECT_EQ(a().pixel(x, 10), red) << x;
    }
    expect_quiet();
    // One of them appears after all.
    add("nobody", blue);
    until([&] { return a().pixel(100, 10) == blue; });
    EXPECT_EQ(a().pixel(20, 10), red);
}

TEST_F(WindowPicturesTest, WithoutTheProtocolNobodyIsAsked) {
    compositor = std::make_unique<test::Compositor>(
        *loop, test::Compositor::Options{.without = {"ext_image_copy_capture_manager_v1"}});
    seat().keymap = keymap();
    add("mail", green);
    start(bar("'mail'"));
    EXPECT_EQ(a().pixel(5, 10), red);
    EXPECT_EQ(shell->screen().toolkit().pictures.windows(), nullptr);
}

TEST_F(WindowPicturesTest, TheWindowMayCloseMeanwhile) {
    auto &mail = add("mail", green);
    auto &chat = add("chat", blue);
    chat.fault = Fault::silent;
    start(bar("'mail', 'chat'"));
    until([&] { return a().pixel(5, 10) == green; });
    EXPECT_EQ(compositor->running_captures(), 1U);
    compositor->remove_program(chat);
    until([&] { return a().pixel(60, 10) == red; });
    EXPECT_EQ(compositor->running_captures(), 0U);
    compositor->remove_program(mail);
    until([&] { return a().pixel(5, 10) == red; });
    EXPECT_EQ(pictures().bytes(), 0U);
}

TEST_F(WindowPicturesTest, TheElementMayGoMeanwhile) {
    auto &mail = add("mail", green);
    mail.fault = Fault::silent;
    start(bar("'mail'"));
    until([&] { return compositor->running_captures() == 1; });
    command("off");
    settle();
    EXPECT_EQ(compositor->running_captures(), 0U);
    EXPECT_EQ(compositor->program_lists(), 0U);
}

TEST_F(WindowPicturesTest, RefreshesWhileSomebodyLooks) {
    auto &mail = add("mail", green);
    start(bar("'mail'", "refresh_every = 5"));
    until([&] { return a().pixel(5, 10) == green; });
    compositor->change_program(mail, blue, {80, 40});
    pass(4500ms);
    EXPECT_EQ(a().pixel(5, 10), green) << "too early";
    pass(600ms);
    until([&] { return a().pixel(5, 10) == blue; });
    EXPECT_EQ(mail.captures, 2);
    // Behind a lock screen, nothing is drawn.
    compositor->hold_frames = true;
    pass(1min);
    const int captures = mail.captures;
    pass(1min);
    EXPECT_EQ(mail.captures, captures);
    compositor->change_program(mail, green, {80, 40});
    compositor->hold_frames = false;
    compositor->finish_frames();
    pass(6s);
    until([&] { return a().pixel(5, 10) == green; });
}

TEST_F(WindowPicturesTest, AFailureLeavesTheOldPicture) {
    auto &mail = add("mail", green);
    start(bar("'mail'", "refresh_every = 5"));
    until([&] { return a().pixel(5, 10) == green; });
    mail.fault = Fault::unknown;
    expected = {"No picture of window mail. The compositor could not take a picture of the window"};
    pass(6s);
    EXPECT_EQ(mail.asked, 2);
    EXPECT_EQ(a().pixel(5, 10), green);
    compositor->change_program(mail, blue, {80, 40});
    pass(6s);
    until([&] { return a().pixel(5, 10) == blue; });
}

TEST_F(WindowPicturesTest, AnotherOneCanBeAskedFor) {
    auto &mail = add("mail", green);
    auto &chat = add("chat", blue);
    chat.fault = Fault::unknown;
    expected = {"No picture of window chat. The compositor could not take a picture of the window"};
    start(bar("'mail', 'chat'"));
    until([&] { return a().pixel(5, 10) == green && a().pixel(60, 10) == red; });
    compositor->change_program(mail, blue, {80, 40});
    auto &toolkit = shell->screen().toolkit().pictures;
    toolkit.take_window("mail");
    toolkit.take_window("chat");
    toolkit.take_window("nobody");
    until([&] { return a().pixel(5, 10) == blue && a().pixel(60, 10) == blue; });
    EXPECT_EQ(mail.captures, 2);
}

TEST_F(WindowPicturesTest, OnlyALargerSizeNeedsANewPicture) {
    auto &mail = add("mail", green, {400, 200});
    start(bar("'mail'"));
    until([&] { return a().pixel(5, 10) == green; });
    command("width", "20");
    settle();
    EXPECT_EQ(mail.captures, 1);
    command("width", "120");
    command("height", "60");
    until([&] { return mail.captures == 2; });
    settle();
    EXPECT_EQ(a().pixel(100, 50), green);
    EXPECT_EQ(pictures().bytes(), 120U * 60 * 4);
}

TEST_F(WindowPicturesTest, OneWindowInManyPlacesIsTakenOnce) {
    auto &mail = add("mail", green);
    start(bar("'mail', 'mail', 'mail'"));
    until([&] { return a().pixel(100, 10) == green; });
    settle();
    EXPECT_EQ(mail.captures, 1);
    EXPECT_EQ(pictures().bytes(), 40U * 20 * 4);
}

TEST_F(WindowPicturesTest, AnElementCanChangeToAnotherWindow) {
    add("mail", green);
    auto &chat = add("chat", blue);
    chat.fault = Fault::silent;
    start(R"(
local minnow = require("minnow")
local ui = require("minnow.ui")
local state = minnow.state { source = "picture:mail" }
minnow.command("show", function(source) state.source = source end)
ui.bar { id = "a", height = 20, content = function()
  return ui.image { source = function() return state.source end, width = 40, height = 20,
    refresh_every = 5, fallback = { source = "", background = "#ff0000" } }
end })");
    const auto middle = [&] { return a().pixel(a().size().width / 2, 10); };
    const auto left = [&] { return a().pixel(5, 10); };
    until([&] { return left() == green || middle() == green; });
    command("show", "picture:chat");
    settle();
    EXPECT_TRUE(left() == green || middle() == green) << "the old one stays until then";
    // The old window gets another picture in between.
    pass(1500ms);
    compositor->change_program(chat, blue, {80, 40});
    until([&] { return left() == blue || middle() == blue; });
    command("show", "picture:nobody");
    until([&] { return left() == red || middle() == red; });
    command("show", "picture:mail");
    until([&] { return left() == green || middle() == green; });
    command("show", "");
    settle();
    EXPECT_EQ(pictures().bytes(), 0U);
}

} // namespace
} // namespace minnow::shell
