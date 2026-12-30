// Elements that need the GPU, in windows of a config.
#include "fixture.hpp"
#include "unit/gpu/fake_module.hpp"
#include "unit/script/examples.hpp"

#include <dlfcn.h>

namespace minnow::shell {
namespace {

using gpu::FakeModule;

constexpr std::uint32_t yellow = 0xffffff00;

class GraphicsTest : public ShellTest {
  protected:
    GraphicsTest() { gpu = {.module = FAKE_MODULE, .quiet = 1h}; }

    static FakeModule &fake() {
        void *library = dlopen(FAKE_MODULE, RTLD_NOW | RTLD_NOLOAD);
        if (library == nullptr) {
            throw std::runtime_error("the module is not loaded");
        }
        auto *find = reinterpret_cast<gpu::FakeModuleFunction *>(dlsym(library, "fake_module"));
        dlclose(library);
        return *find();
    }
    bool loaded() const {
        const auto *graphics = shell->screen().graphics();
        return graphics && graphics->loaded();
    }
    // Two bars, a and b. Each shows what its function returns, 20 pixels high.
    static std::string bars(const std::string &a, const std::string &b = "ui.text { 'b' }",
                            const std::string &more = {}) {
        return R"(
local minnow = require("minnow")
local ui = require("minnow.ui")
local state = minnow.state { on = true, color = "#0000ff" }
minnow.command("off", function() state.on = false end)
minnow.command("on", function() state.on = true end)
minnow.command("color", function(color) state.color = color end)
)" + more + "\nui.bar { id = 'a', height = 20, content = function() return " +
               a + " end }\nui.bar { id = 'b', height = 20, content = function() return " + b +
               " end }";
    }
    // Yellow while it works, and red without the GPU.
    static constexpr const char *shader =
        R"(ui.shader { code = "yellow", width = 50, height = 20, visible = function() return state.on end,
             fallback = { background = "#ff0000" } })";
    // In steps, because a timer may start another one.
    void pass(Loop::Duration time) {
        for (int i = 0; i < 20; ++i) {
            loop->skip(time / 20);
            settle();
        }
    }
    test::Surface &a() const { return window("minnow-a"); }
    test::Surface &b() const { return window("minnow-b"); }
};

TEST_F(GraphicsTest, NothingIsLoadedWithoutAReason) {
    start(bars("ui.text { 'a' }"));
    EXPECT_EQ(shell->screen().graphics(), nullptr);
}

TEST_F(GraphicsTest, OnlyTheWindowThatNeedsItUsesTheGpu) {
    start(bars(shader, "ui.text { 'b' }", "ui.defaults { gpu = { unload_after = 0 } }"));
    EXPECT_TRUE(loaded());
    EXPECT_EQ(a().pixel(5, 5), yellow);
    EXPECT_EQ(compositor->dmabufs.accepted, 1);
    EXPECT_GE(fake().pictures, 1);
    command("off");
    until([&] { return !loaded(); });
    settle();
    EXPECT_NE(a().pixel(5, 5), yellow);
    EXPECT_EQ(compositor->dmabufs.alive, 0);
    command("on");
    EXPECT_TRUE(loaded());
    EXPECT_EQ(a().pixel(5, 5), yellow);
}

TEST_F(GraphicsTest, AStillShaderCostsNothing) {
    start(bars(shader, "ui.text { 'b' }", "ui.defaults { gpu = { unload_after = 80000 } }"));
    // Now it rests.
    pass(1min);
    const int before = a().commits;
    pass(10min);
    EXPECT_EQ(a().commits, before);
    const auto now = Loop::Clock::now();
    loop->turn(200ms);
    EXPECT_GE(Loop::Clock::now() - now, 190ms) << "something woke up";
    EXPECT_EQ(a().pixel(5, 5), yellow);
}

TEST_F(GraphicsTest, FollowsTheTimesOfTheConfig) {
    start(bars(shader, "ui.text { 'b' }",
               "ui.defaults { gpu = { rest_after = 50, unload_after = 100 } }"));
    const int before = a().commits;
    pass(140s);
    EXPECT_TRUE(loaded());
    pass(20s);
    EXPECT_FALSE(loaded());
    // The picture stays, without another frame.
    EXPECT_EQ(a().commits, before);
    EXPECT_EQ(a().pixel(5, 5), yellow);
}

TEST_F(GraphicsTest, WithoutTheGpuTheFallbackIsShownAndReportedOnce) {
    gpu.module = "/there/is/no/such/module.so";
    expected = {"Minnow leaves out a shader (init.lua:9): Could not load the graphics driver: "
                "/there/is/no/such/module.so: cannot open shared object file: No such file or "
                "directory"};
    start(bars(shader, shader));
    EXPECT_EQ(a().pixel(5, 5), red);
    EXPECT_EQ(b().pixel(5, 5), red);
    command("off");
    command("on");
    EXPECT_EQ(a().pixel(5, 5), red);
}

TEST_F(GraphicsTest, NoWrongFrameIsShownWithoutTheGpu) {
    gpu.module = "/there/is/no/such/module.so";
    start(bars(shader));
    expected = messages;
    EXPECT_EQ(messages.size(), 1U);
    EXPECT_EQ(a().commits, b().commits);
}

// The first size a window asks for is already that of the fallback.
TEST_F(GraphicsTest, AWindowOpensWithTheSizeOfItsFallback) {
    gpu.module = "/there/is/no/such/module.so";
    start(bars(shader, "ui.text { 'b' }", R"(
local panel = ui.panel { id = "p", open = false, content = function()
  return ui.shader { code = "yellow", width = 50, height = 20, fallback = { width = 90 } }
end }
minnow.command("open", function() panel:toggle() end))"));
    expected = messages;
    EXPECT_EQ(messages.size(), 1U);
    command("open");
    EXPECT_EQ(window("minnow-p").size(), (wayland::Size{90, 20}));
    EXPECT_EQ(window("minnow-p").acknowledgements, 1);
}

TEST_F(GraphicsTest, AConfigCanForbidIt) {
    start(bars(shader, "ui.box { blur = 5, width = 50, height = 20 }",
               "ui.defaults { gpu = { enabled = false } }"));
    EXPECT_EQ(shell->screen().graphics(), nullptr);
    EXPECT_EQ(a().pixel(5, 5), red);
}

TEST_F(GraphicsTest, AResetIsHardlyNoticed) {
    const auto row =
        std::string("ui.row { ") + shader +
        ", ui.box { width = 50, height = 20, background = function() return state.color "
        "end } }";
    start(bars(row, row));
    const auto shows = [&](std::uint32_t left, std::uint32_t right) {
        return std::ranges::all_of(std::array{&a(), &b()}, [&](const auto *window) {
            return window->pixel(5, 5) == left && window->pixel(55, 5) == right;
        });
    };
    EXPECT_TRUE(shows(yellow, blue));
    fake().lost = true;
    command("color", "#00ff00");
    until([&] { return shows(yellow, green); });
    EXPECT_FALSE(fake().lost);
    fake().lost = true;
    command("color", "#ff0000");
    until([&] { return shows(yellow, red); });
    // The third time was too much.
    fake().lost = true;
    command("color", "#00ff00");
    until([&] { return shows(red, green); });
    settle();
    EXPECT_FALSE(loaded());
    ASSERT_EQ(messages.size(), 1U);
    EXPECT_TRUE(messages[0].contains("The GPU was reset 3 times")) << messages[0];
    expected = messages;
    // Perhaps the new config is better.
    shell->reload();
    until([&] { return shows(yellow, blue); });
}

// The window shows no frame between the failure and the new config.
TEST_F(GraphicsTest, AReloadTriesAgainAlsoInAWindowThatWaits) {
    start(bars(R"(ui.row { ui.box { width = 50, height = 20,
        background = function() return state.color end }, )" +
               std::string(shader) + " }"));
    EXPECT_EQ(a().pixel(60, 5), yellow);
    compositor->hold_frames = true;
    fake().cannot_draw = true;
    command("color", "#00ff00");
    EXPECT_EQ(a().pixel(5, 5), green);
    EXPECT_NE(a().pixel(60, 5), yellow);
    ASSERT_EQ(messages.size(), 1U);
    expected = messages;
    shell->reload();
    until([&] { return shell->screen().graphics()->problem().empty(); });
    compositor->hold_frames = false;
    compositor->finish_frames();
    until([&] { return a().pixel(5, 5) == blue; });
    settle();
    EXPECT_EQ(a().pixel(60, 5), yellow);
}

TEST_F(GraphicsTest, NothingIsLoadedForRowsOfAListIfItIsForbidden) {
    start(bars(R"(ui.list { width = 50, height = 20, items = { 1, 2 }, row_height = 20,
        function() return ui.box { height = 20, blur = 4, fallback = { background = "#ff0000" } } end })",
               "ui.text { 'b' }", "ui.defaults { gpu = { enabled = false } }"));
    EXPECT_EQ(shell->screen().graphics(), nullptr);
    EXPECT_EQ(a().pixel(5, 5), red);
}

// Two elements with the same mistake, on two monitors: the config has one mistake.
TEST_F(GraphicsTest, TheSameMistakeOfAShaderIsReportedOnce) {
    compositor->add_output({.compositor = *compositor, .name = "SECOND", .x = 1920});
    const std::string wrong =
        R"(ui.shader { code = "blue", width = 50, height = 20, fallback = { background = "#ff0000" } })";
    start(bars("ui.row { " + wrong + ", " + wrong + " }"));
    settle();
    ASSERT_EQ(windows("minnow-a").size(), 2U);
    for (const auto *bar : windows("minnow-a")) {
        EXPECT_EQ(bar->pixel(5, 5), red);
        EXPECT_EQ(bar->pixel(55, 5), red);
    }
    ASSERT_EQ(shell->problems().size(), 1U);
    EXPECT_EQ(shell->problems()[0].line, 9);
    EXPECT_EQ(messages.size(), 1U);
    expected = messages;
}

TEST_F(GraphicsTest, AShaderWithAMistakeIsAProblemOfTheConfig) {
    start(bars(R"(ui.shader { code = "blue", width = 50, height = 20,
        fallback = { background = "#ff0000" } })",
               shader));
    settle();
    EXPECT_EQ(a().pixel(5, 5), red);
    EXPECT_EQ(b().pixel(5, 5), yellow);
    ASSERT_EQ(shell->problems().size(), 1U);
    EXPECT_EQ(shell->problems()[0].file, "init.lua");
    EXPECT_EQ(shell->problems()[0].line, 9);
    EXPECT_EQ(shell->problems()[0].message, "shader:1: this is not a color");
    expected = messages;
    EXPECT_EQ(messages.size(), 1U);
}

// Other code in another state is another try.
TEST_F(GraphicsTest, AnotherShaderInAnotherStateMayWork) {
    start(bars(R"(ui.shader { code = "blue", width = 50, height = 20, hover = { code = "yellow" },
        fallback = { background = "#ff0000" } })"));
    settle();
    EXPECT_EQ(a().pixel(5, 5), red);
    seat().enter(a(), 10, 10);
    settle();
    EXPECT_EQ(a().pixel(5, 5), yellow);
    seat().leave(a());
    settle();
    EXPECT_EQ(a().pixel(5, 5), red);
    expected = messages;
    EXPECT_EQ(messages.size(), 1U);
}

TEST_F(GraphicsTest, ShowsAnotherWindowWhileItIsThere) {
    auto &mail = compositor->add_program({.identifier = "mail", .size = {64, 32}, .color = blue});
    start(bars(R"(ui.image { source = "window:mail", width = 40, height = 20,
        visible = function() return state.on end, fallback = { background = "#ff0000" } })"));
    until([&] { return a().pixel(20, 10) == blue; });
    settle();
    const int captures = mail.captures;
    compositor->change_program(mail, green, {64, 32});
    until([&] { return a().pixel(20, 10) == green; });
    EXPECT_EQ(mail.captures, captures + 1);
    // Nobody looks, so nobody copies.
    command("off");
    compositor->change_program(mail, blue, {64, 32});
    settle();
    EXPECT_EQ(mail.captures, captures + 1);
    EXPECT_EQ(compositor->dmabufs.alive, 0);
    command("on");
    until([&] { return a().pixel(20, 10) == blue; });
    // When it is closed, there is nothing to show any more.
    compositor->remove_program(mail);
    until([&] { return a().pixel(20, 10) == red; });
}

// The least that a config can ask for.
TEST_F(GraphicsTest, ShowsAnotherWindowEvenIfItRestsAtOnce) {
    auto &mail = compositor->add_program({.identifier = "mail", .size = {64, 32}, .color = blue});
    start(bars(R"(ui.image { source = "window:mail", width = 40, height = 20 })", "ui.text { 'b' }",
               "ui.defaults { gpu = { rest_after = 0, unload_after = 0 } }"));
    until([&] { return a().pixel(20, 10) == blue; });
    for (const auto color : {green, red, blue}) {
        compositor->change_program(mail, color, {64, 32});
        until([&] { return a().pixel(20, 10) == color; });
    }
    until([&] { return !loaded(); });
    const int commits = a().commits;
    loop->turn(100ms);
    settle();
    EXPECT_EQ(a().commits, commits);
}

// Monitors and configs come and go while the compositor has not shown a frame yet.
TEST_F(GraphicsTest, MonitorsAndReloadsWhileTheCompositorWaits) {
    auto &mail = compositor->add_program({.identifier = "mail", .size = {64, 32}, .color = blue});
    for (const bool close_first : {true, false}) {
        auto &second = compositor->add_output({.compositor = *compositor, .name = "SECOND"});
        if (shell == nullptr) {
            start(bars("ui.row { " + std::string(shader) +
                           R"(, ui.image { source = "window:mail", width = 40, height = 20 } })",
                       "ui.text { 'b' }", "ui.defaults { gpu = { rest_after = 0 } }"));
        } else {
            shell->reload();
        }
        until([&] { return windows("minnow-a").size() == 2; });
        settle();
        compositor->hold_frames = true;
        command("off");
        compositor->remove_output(second, close_first);
        shell->reload();
        settle();
        compositor->change_program(mail, green, {64, 32});
        settle();
        command("on");
        shell->reload();
        compositor->hold_frames = false;
        compositor->finish_frames();
        until([&] {
            return !a().content.empty() && a().pixel(5, 5) == yellow && a().pixel(70, 10) == green;
        });
        compositor->change_program(mail, blue, {64, 32});
        until([&] { return a().pixel(70, 10) == blue; });
    }
}

// Another program decides how large its window is, and so how much graphics memory
// a picture of it takes.
TEST_F(GraphicsTest, AHugeWindowIsNotShown) {
    auto &mail = compositor->add_program({.identifier = "mail", .size = {64, 32}, .color = blue});
    start(bars(R"(ui.image { source = "window:mail", width = 40, height = 20,
        fallback = { background = "#ff0000" } })"));
    until([&] { return a().pixel(20, 10) == blue; });
    compositor->change_program(mail, green, {9000, 8});
    until([&] { return a().pixel(20, 10) == red; });
    EXPECT_EQ(compositor->dmabufs.alive, 0);
    ASSERT_EQ(messages.size(), 1U);
    EXPECT_TRUE(messages[0].contains("larger than")) << messages[0];
    expected = messages;
}

TEST_F(GraphicsTest, AnUnknownWindowShowsTheFallback) {
    compositor->add_program({.identifier = "mail", .size = {64, 32}, .color = blue});
    start(bars(R"(ui.image { source = "window:other", width = 40, height = 20,
        fallback = { background = "#ff0000" } })"));
    until([&] { return a().pixel(20, 10) == red; });
}

TEST_F(GraphicsTest, WithoutTheProtocolsALivePictureLoadsNothing) {
    start(bars(R"(ui.image { source = "window:mail", width = 40, height = 20,
        fallback = { background = "#ff0000" } })"));
    EXPECT_EQ(shell->screen().graphics(), nullptr);
    EXPECT_EQ(a().pixel(20, 10), red);
}

// With the real module, but never on the graphics card.
class SoftwareGraphicsTest : public GraphicsTest {
  protected:
    SoftwareGraphicsTest() {
        gpu = {.module = MINNOW_BUILT_GPU_MODULE, .quiet = 1h, .device = {.software = true}};
        compositor->dmabufs.modifiers.clear(); // this renderer cannot share pictures
    }
    static int red_of(std::uint32_t pixel) { return static_cast<int>(pixel >> 16 & 255); }
};

TEST_F(SoftwareGraphicsTest, DrawsShadersWithTheirInputs) {
    start(bars(R"(ui.shader {
        width = 100, height = 20,
        code = [[
          uniform float strength;
          uniform float scale;
          uniform vec4 tint;
          vec4 color(vec2 position) {
            return position.x < 50.0 ? tint : vec4(strength, scale, 0, 1);
          }
        ]],
        inputs = function() return { strength = 0.5, tint = state.color } end,
    })"));
    EXPECT_EQ(a().pixel(10, 10), blue);
    EXPECT_NEAR(red_of(a().pixel(80, 10)), 128, 1);
    EXPECT_EQ(a().pixel(80, 10) & 0xff00, 0xff00U);
    command("color", "#00ff00");
    EXPECT_EQ(a().pixel(10, 10), green);
}

TEST_F(SoftwareGraphicsTest, BlursWhatIsBehindAlsoAfterAChange) {
    // Two halves, and glass over the line between them.
    start(bars(R"(ui.box { width = 200, height = 20,
        ui.row { ui.box { width = 100, height = 20, background = function() return state.color end },
                 ui.box { width = 100, height = 20, background = "#ff0000" } },
        ui.box { position = "absolute", left = 80, top = 0, width = 40, height = 20, blur = 4 },
    })"));
    const auto middle = red_of(a().pixel(99, 10));
    EXPECT_GT(middle, 60);
    EXPECT_LT(middle, 195);
    EXPECT_EQ(a().pixel(60, 10), blue);
    command("color", "#00ff00");
    EXPECT_EQ(a().pixel(99, 10) & 255, 0U) << "no blue is left";
    EXPECT_NEAR(red_of(a().pixel(99, 10)), middle, 1);
}

// Two changes overlap, and the area around both ends in the middle of the glass.
TEST_F(SoftwareGraphicsTest, JoinedChangesDoNotCutThroughGlass) {
    start(R"(
local minnow = require("minnow")
local ui = require("minnow.ui")
local state = minnow.state { color = "#0000ff" }
minnow.command("color", function(color) state.color = color end)
local function box(left, top, width, height, color)
  return ui.box { position = "absolute", left = left, top = top, width = width, height = height,
                  background = color }
end
local function changing() return state.color end
ui.bar { id = "a", height = 60, content = function() return ui.box {
  width = 300, height = 60,
  box(100, 0, 60, 25, "#ff0000"), box(160, 0, 60, 25, "#00ff00"),
  box(0, 0, 20, 60, changing), box(10, 40, 150, 20, changing),
  ui.box { position = "absolute", left = 100, top = 0, width = 100, height = 20, blur = 4 },
} end })");
    const auto glass = [&] {
        std::vector<std::uint32_t> row;
        for (int x = 100; x < 200; ++x) {
            row.push_back(a().pixel(x, 10));
        }
        return row;
    };
    const auto before = glass();
    command("color", "#ffffff");
    EXPECT_EQ(a().pixel(50, 50), 0xffffffff);
    EXPECT_EQ(glass(), before);
}

// Everything at once, coming and going at random. After each change, the picture has to be
// the same as if all of it was drawn again, and on the way no frame is empty or half done.
TEST_F(SoftwareGraphicsTest, RandomChangesLeaveNothingBehind) {
    start(R"lua(
local minnow = require("minnow")
local ui = require("minnow.ui")
local state = minnow.state { a = 30, b = 60, c = 90, glass = 3, fade = 1, top = 0, round = 9,
                             shader = 1, pane = 1, group = 1 }
minnow.command("set", function(text)
  for name, value in text:gmatch("(%w+)=(%S+)") do state[name] = tonumber(value) end
end)
local function shade(name)
  return function() return string.format("#%02x%02x40", state[name], 255 - state[name]) end
end
local function at(options)
  options.position = "absolute"
  return ui.box(options)
end
local function shader(options)
  options.position = "absolute"
  options.code = [[
    uniform float strength;
    uniform vec4 tint;
    vec4 color(vec2 position) {
        return vec4(tint.rgb, strength * position.x / size.x); }
  ]]
  options.inputs = function() return { strength = state.fade, tint = shade("b")() } end
  options.visible = function() return state.shader == 1 end
  options.fallback = { background = "#ff00ff" }
  return ui.shader(options)
end
ui.bar { id = "a", height = 120, content = function()
  return ui.box { width = 400, height = 120, background = "#202020",
    at { left = 0, top = 0, width = 80, height = 60, background = shade("a") },
    at { left = 60, top = 30, width = 90, height = 70, background = shade("b"), radius = 12 },
    at { left = 170, top = 5, width = 100, height = 110, overflow = "hidden",
         radius = function() return state.round end, background = "#404080",
      at { left = 0, top = function() return -state.top end, width = 100, height = 300,
        at { left = 10, top = 10, width = 60, height = 90, background = shade("c") },
        shader { left = 20, top = 60, width = 70, height = 50, radius = 8 },
        at { left = 5, top = 40, width = 80, height = 40, radius = 6, background = "#ffffff30",
             blur = function() return state.glass end,
             visible = function() return state.pane == 1 end },
        at { left = 30, top = 130, width = 60, height = 100, background = shade("a") } } },
    at { left = 280, top = 10, width = 90, height = 100,
         opacity = function() return state.fade end,
         visible = function() return state.group == 1 end,
      at { left = 0, top = 0, width = 60, height = 60, background = shade("c") },
      at { left = 20, top = 20, width = 60, height = 60, background = "#00000040", blur = 4 },
      shader { left = 10, top = 70, width = 60, height = 20 } },
    at { left = 40, top = 20, width = 260, height = 30, radius = 10, background = "#ffffff20",
         blur = function() return state.glass end, opacity = function() return state.fade end,
         visible = function() return state.pane == 1 end },
    at { left = 390, top = 0, width = 10, height = 120, background = "#ffffff" },
  }
end })lua");
    ASSERT_TRUE(loaded());
    int unfinished = 0;
    a().on_commit = [&] {
        const auto &shown = a();
        const int x = shown.pixels.width * 395 / 1920;
        unfinished +=
            shown.pixel(x, 1) != 0xffffffff || shown.pixel(x, shown.pixels.height - 2) != 0xffffffff
                ? 1
                : 0;
    };
    unsigned random = 7;
    const auto roll = [&](unsigned below) {
        random = random * 1103515245 + 12345;
        return static_cast<int>(random / 65536 % below);
    };
    const std::vector<std::pair<std::string, unsigned>> numbers{
        {"a", 256}, {"b", 256}, {"c", 256}, {"glass", 9}, {"top", 120}, {"round", 40}};
    int on_cpu = 0;
    std::uint32_t scale = 120;
    for (int i = 0; i < 150; ++i) {
        if (i % 25 == 24) {
            scale = scale == 120 ? 150 : 120;
            a().set_scale(scale);
            settle();
        }
        std::string change;
        for (int count = roll(3) + 1; count > 0; --count) {
            const auto &[name, below] = numbers[static_cast<std::size_t>(roll(6))];
            change += name + "=" + std::to_string(roll(below)) + " ";
        }
        if (roll(4) == 0) {
            change += "fade=" + std::to_string(roll(5) / 4.0) + " ";
        }
        for (const std::string name : {"shader", "pane", "group"}) {
            if (roll(4) == 0) {
                change += name + "=" + std::to_string(roll(2)) + " ";
            }
        }
        command("set", change);
        on_cpu += shell->screen().views().front()->scene()->tree().needs_gpu() ? 0 : 1;
        const auto after = a().content;
        // Another scale and back draws everything again.
        a().set_scale(240);
        settle();
        a().set_scale(scale);
        settle();
        int worst = 0;
        ASSERT_EQ(after.size(), a().content.size());
        for (std::size_t at = 0; at < after.size(); ++at) {
            for (const int shift : {0, 8, 16, 24}) {
                worst = std::max(worst, std::abs(static_cast<int>(after[at] >> shift & 255) -
                                                 static_cast<int>(a().content[at] >> shift & 255)));
            }
        }
        ASSERT_LE(worst, 1) << "after step " << i << ": " << change;
    }
    EXPECT_EQ(unfinished, 0);
    EXPECT_GT(on_cpu, 5) << "it never changed sides";
    a().on_commit = nullptr;
}

TEST_F(SoftwareGraphicsTest, AMovingShaderFollowsItsFrameRate) {
    start(bars(R"(ui.shader { width = 50, height = 20, frame_rate = 20,
        code = "uniform float time; vec4 color(vec2 position) { return vec4(fract(time), 0, 0, 1); }",
        visible = function() return state.on end })"));
    const int before = a().painted;
    const auto turn_for = [&](Loop::Duration time) {
        const auto end = Loop::Clock::now() + time;
        while (Loop::Clock::now() < end) {
            loop->turn(20ms);
        }
    };
    turn_for(500ms);
    EXPECT_GE(a().painted, before + 4);
    EXPECT_LE(a().painted, before + 12);
    command("off");
    const int after = a().painted;
    turn_for(200ms);
    EXPECT_EQ(a().painted, after);
}

TEST_F(SoftwareGraphicsTest, ShowsWhereAShaderHasAMistake) {
    start(bars("ui.shader { width = 50, height = 20, fallback = { background = \"#ff0000\" }, "
               "code = \"vec4 color(vec2 p) {\\n return blue; }\" }"));
    ASSERT_EQ(shell->problems().size(), 1U);
    EXPECT_EQ(shell->problems()[0].line, 9);
    EXPECT_TRUE(shell->problems()[0].message.starts_with("shader:2: "))
        << shell->problems()[0].message;
    EXPECT_EQ(a().pixel(5, 5), red);
    expected = messages;
}

// They are run as they are in docs/example-configs.md. Lists of windows and players are
// empty here.
TEST_F(SoftwareGraphicsTest, TheExampleConfigsWork) {
    const auto config = [](std::string_view word) {
        const auto found = std::ranges::find_if(script::examples(), [&](const auto &example) {
            return example.place.starts_with("docs/example-configs.md") &&
                   example.code.contains(word);
        });
        return found == script::examples().end() ? std::string() : found->code;
    };
    start(config("ui.shader"));
    ASSERT_TRUE(loaded());
    const auto &bar = *compositor->window();
    const int before = bar.painted;
    const auto left = bar.pixel(bar.pixels.width / 2 - 60, 18);
    EXPECT_NE(left, 0xff5080d0) << "this is the fallback";
    EXPECT_NE(left, bar.pixel(bar.pixels.width / 2 + 60, 18));
    until([&] { return bar.painted > before + 3; });

    write(config("blur = 12"));
    shell->reload();
    settle();
    write(config("live_picture"));
    shell->reload();
    settle();
    command("overview");
    EXPECT_EQ(windows("minnow-overview").size(), 1U);
    EXPECT_TRUE(shell->problems().empty());
}

} // namespace
} // namespace minnow::shell
