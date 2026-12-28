// Elements that need the GPU, in windows of a config.
#include "fixture.hpp"
#include "unit/gpu/fake_module.hpp"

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
    start(bars(shader));
    const int before = a().commits;
    const auto end = Loop::Clock::now() + 300ms;
    int turns = 0;
    while (Loop::Clock::now() < end) {
        loop->turn(100ms);
        ++turns;
    }
    EXPECT_EQ(a().commits, before);
    EXPECT_LE(turns, 5);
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

} // namespace
} // namespace minnow::shell
