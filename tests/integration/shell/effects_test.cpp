// What only the GPU can draw, in the real minnow on real compositors. They use a software
// renderer that shares pictures as a graphics card would, and so does Minnow.
#include "fixture.hpp"

#include <algorithm>
#include <iostream>
#include <map>
#include <optional>
#include <sstream>

namespace minnow::test {
namespace {

constexpr std::uint32_t black = 0xff000000, yellow = 0xffffff00;

// Windows of another program. 100 pixels at the left are green, the rest has the color of
// the window.
constexpr const char *programs = R"(
    local minnow = require("minnow")
    local ui = require("minnow.ui")
    local state = minnow.state { one = "#0000ff", two = "#ffff00" }
    local all = {}
    for _, name in ipairs { "one", "two" } do
      all[name] = ui.window { id = name, title = name, width = 200, height = 120,
        background = function() return state[name] end,
        content = function() return ui.box { width = 100, height = 2000, background = "#00ff00" } end }
    end
    minnow.command("open", function(name) all[name]:open() end)
    minnow.command("close", function(name) all[name]:close() end)
    minnow.command("color", function(name, color) state[name] = color end)
)";

// A bar over everything with a picture of each window, 128x72. Red is the fallback.
std::string previews(const std::string &more = {}, const std::string &bar = {}) {
    return R"(
        local minnow = require("minnow")
        local ui = require("minnow.ui")
        local windows = require("minnow.windows")
        local state = minnow.state { on = true }
        )" +
           more + R"(
        ui.bar { id = "previews", height = 72, layer = "overlay", background = "#000000",
          open = function() return state.on end, )" +
           bar + R"(
          content = function()
            return ui.row { ui.each { items = function() return windows.all end, key = "id",
              function(window)
                return ui.image { width = 128, height = 72, fit = "fill",
                  source = function() return window.live_picture or "" end,
                  fallback = { background = "#ff0000" } }
              end } }
          end }
        local function find(title)
          for _, window in ipairs(windows.all) do
            if window.title == title then return window end
          end
        end
        minnow.command("show", function(on) state.on = on == "true" end)
        minnow.command("fullscreen", function(title, on) find(title).fullscreen = on == "true" end)
        minnow.command("minimize", function(title, on) find(title).minimized = on == "true" end)
        minnow.command("windows", function() return tostring(#windows.all) end)
        minnow.command("possible", function(title)
          return tostring(find(title).live_picture ~= nil) end)
    )";
}

constexpr const char *crashes =
    "Sway 1.12 with the software renderer crashes when a window closes while its picture is shared";

class EffectsTest : public ShellTest {
  protected:
    EffectsTest() {
        drawing = Desktop::Drawing::shared;
        monitors = 1;
    }

    void SetUp() override {
        if (drawing == Desktop::Drawing::shared && !Desktop::can_share()) {
            GTEST_SKIP() << "This needs /dev/udmabuf, and the headers of wlroots at build time";
        }
        ShellTest::SetUp();
        if (!desktop) {
            return;
        }
        // Minnow takes the module from the folder next to its own.
        const auto place = desktop->folder() / "program";
        std::filesystem::create_directories(place / "shell");
        std::filesystem::create_directories(place / "gpu");
        std::filesystem::copy_file(MINNOW, place / "shell" / "minnow");
        std::filesystem::create_symlink(MINNOW_SOFTWARE_GPU, place / "gpu" / "minnow-gpu.so");
        program = place / "shell" / "minnow";
        other_ = folder / "other";
        std::filesystem::create_directories(other_ / "minnow");
        std::filesystem::permissions(other_, std::filesystem::perms::owner_all);
    }
    void TearDown() override {
        if (HasFailure() && desktop) {
            // As text: an empty file put in as a stream would stop std::cerr.
            const auto text = [](const std::filesystem::path &file) {
                std::ifstream stream(file);
                return std::string(std::istreambuf_iterator(stream), {});
            };
            std::cerr << "Log of minnow:\n"
                      << log() << "Log of the other program:\n"
                      << text(other_ / "log") << "Log of " << GetParam() << ":\n"
                      << text(desktop->folder() / "log");
        }
        if (programs_ > 0) {
            kill(programs_, SIGKILL);
            waitpid(programs_, nullptr, 0);
        }
        ShellTest::TearDown();
    }

    // Runs something as in the other program, which has folders of its own.
    template <class Function> auto elsewhere(const Function &function) const {
        const std::string config = folder / "config", run = folder / "run";
        setenv("XDG_CONFIG_HOME", other_.c_str(), 1);
        setenv("XDG_RUNTIME_DIR", other_.c_str(), 1);
        setenv("WAYLAND_DISPLAY", socket_.c_str(), 1);
        auto result = function();
        setenv("XDG_CONFIG_HOME", config.c_str(), 1);
        setenv("XDG_RUNTIME_DIR", run.c_str(), 1);
        setenv("WAYLAND_DISPLAY", desktop->socket(), 1);
        return result;
    }
    void start_programs(const std::string &config = programs, const std::string &socket = {}) {
        socket_ = socket.empty() ? desktop->socket() : socket;
        std::ofstream(other_ / "minnow" / "init.lua") << config;
        const int log = open((other_ / "log").c_str(), O_WRONLY | O_CREAT | O_CLOEXEC, 0600);
        programs_ = elsewhere([&] { return spawn({MINNOW}, log); });
        close(log);
        until([this] { return elsewhere([] { return ctl({"status"}).code; }) == 0; });
    }
    void tell(std::vector<std::string> command) const {
        command.insert(command.begin(), "call");
        const auto answer = elsewhere([&] { return ctl(command); });
        ASSERT_EQ(answer.code, 0) << answer.output;
    }
    static void call(std::vector<std::string> command) {
        command.insert(command.begin(), "call");
        const auto answer = ctl(command);
        ASSERT_EQ(answer.code, 0) << answer.output;
    }
    static void expect_windows(int count) {
        until([count] { return ctl({"call", "windows"}).output == std::to_string(count) + "\n"; });
    }
    // The middle of a picture, on the side with the color of the window.
    void expect_preview(int index, std::uint32_t color, const char *monitor = "HEADLESS-1") const {
        SCOPED_TRACE("picture " + std::to_string(index));
        expect_color(monitor, 128 * index + 120, 36, color);
    }
    static std::string driver() {
        const auto status = ctl({"status"}).output;
        const auto at = status.find("Graphics driver: ");
        return at == std::string::npos ? "" : status.substr(at, status.find('\n', at) - at);
    }
    static bool loaded() { return driver().contains(": loaded"); }
    // Files of a driver that are in its memory.
    static bool has_driver(pid_t process, bool mesa_counts = true) {
        std::ifstream maps("/proc/" + std::to_string(process) + "/maps");
        const std::string text{std::istreambuf_iterator(maps), {}};
        return (mesa_counts && (text.contains("libEGL") || text.contains("libgallium"))) ||
               text.contains("-gpu.so");
    }
    bool sway() const { return std::string_view(GetParam()) == "sway"; }

    // niri runs in a window of Sway.
    const char *first() const {
        return std::string_view(GetParam()) == "niri" ? "winit" : "HEADLESS-1";
    }

    std::filesystem::path other_;
    std::string socket_;
    pid_t programs_ = -1;
};

TEST_P(EffectsTest, PreviewsFollowTheirWindows) {
    if (sway()) {
        GTEST_SKIP() << crashes;
    }
    start_programs();
    tell({"open", "one"});
    start(previews());
    expect_preview(0, blue);
    EXPECT_TRUE(driver().contains("loaded for a live picture")) << driver();
    tell({"color", "one", "#ff00ff"});
    expect_preview(0, 0xffff00ff);
    tell({"open", "two"});
    expect_preview(1, yellow);
    // Closed windows leave nothing behind, and the others go on.
    for (int i = 0; i < 5; ++i) {
        tell({"close", "one"});
        expect_windows(1);
        expect_preview(0, yellow);
        expect_preview(1, black);
        tell({"color", "one", "#0000ff"});
        tell({"open", "one"});
        expect_preview(1, blue);
    }
    tell({"color", "two", "#ff00ff"});
    expect_preview(0, 0xffff00ff);
    EXPECT_EQ(log(), "");
}

TEST_P(EffectsTest, TheProgramCanEndWhileItIsShown) {
    if (sway()) {
        GTEST_SKIP() << crashes;
    }
    start_programs();
    tell({"open", "one"});
    tell({"open", "two"});
    start(previews("ui.defaults { gpu = { unload_after = 0, unload_after_at_most = 0 } }"));
    expect_preview(1, yellow);
    kill(programs_, SIGKILL);
    waitpid(programs_, nullptr, 0);
    programs_ = -1;
    expect_windows(0);
    expect_preview(0, black);
    until([] { return !loaded(); });
    EXPECT_EQ(log(), "");
}

TEST_P(EffectsTest, PreviewsFollowTheSizeOfAWindow) {
    start_programs();
    tell({"open", "two"});
    tell({"open", "one"}); // so none has the whole monitor on Sway
    start(previews());
    // The green part is 100 pixels wide. That is less of a picture of a wide window.
    for (int i = 0; i < 5; ++i) {
        expect_color("HEADLESS-1", 15, 36, green);
        expect_color("HEADLESS-1", 128 + 15, 36, green);
        call({"fullscreen", "one", "true"});
        expect_color("HEADLESS-1", 128 + 15, 36, blue);
        expect_color("HEADLESS-1", 128 + 5, 36, green);
        call({"fullscreen", "one", "false"});
    }
    expect_color("HEADLESS-1", 128 + 15, 36, green);
    tell({"color", "one", "#ff00ff"});
    expect_preview(1, 0xffff00ff);
    EXPECT_EQ(log(), "");
}

TEST_P(EffectsTest, AMinimizedWindowComesBack) {
    if (sway()) {
        GTEST_SKIP() << "Sway cannot minimize windows";
    }
    start_programs();
    tell({"open", "one"});
    start(previews());
    expect_preview(0, blue);
    for (const auto &[text, color] :
         std::map<std::string, std::uint32_t>{{"#ff00ff", 0xffff00ff}, {"#ffff00", yellow}}) {
        call({"minimize", "one", "true"});
        tell({"color", "one", text});
        call({"minimize", "one", "false"});
        expect_preview(0, color);
    }
    // One that is minimized when somebody looks for the first time.
    call({"show", "false"});
    call({"minimize", "one", "true"});
    call({"show", "true"});
    tell({"color", "one", "#0000ff"});
    call({"minimize", "one", "false"});
    expect_preview(0, blue);
    EXPECT_EQ(log(), "");
}

TEST_P(EffectsTest, WindowsInASandboxAreShownButSeeNothing) {
    const auto socket = desktop->sandbox("org.example.App");
    start_programs(programs + previews(), socket);
    tell({"open", "one"});
    // Nothing tells it about windows, not even its own.
    EXPECT_EQ(elsewhere([] { return ctl({"call", "windows"}).output; }), "0\n");
    start(previews());
    expect_preview(0, blue);
    tell({"color", "one", "#ff00ff"});
    expect_preview(0, 0xffff00ff);
    EXPECT_EQ(log(), "");
}

// A picture in two windows at once, here in two bars. Both show it, from one copy.
TEST_P(EffectsTest, APictureCanBeShownTwice) {
    start_programs();
    tell({"open", "one"});
    start(previews() + R"(
        local windows = require("minnow.windows")
        ui.bar { id = "below", position = "bottom", height = 72, background = "#000000",
          content = function()
            return ui.row { ui.each { items = function() return windows.all end, key = "id",
              function(window)
                return ui.image { width = 128, height = 72, fit = "fill",
                  source = function() return window.live_picture or "" end,
                  fallback = { background = "#ff0000" } }
              end } }
          end }
    )");
    expect_preview(0, blue);
    expect_color("HEADLESS-1", 120, 720 - 36, blue);
    tell({"color", "one", "#ff00ff"});
    expect_preview(0, 0xffff00ff);
    expect_color("HEADLESS-1", 120, 720 - 36, 0xffff00ff);
    EXPECT_EQ(log(), "");
}

class TwoMonitorsTest : public EffectsTest {
  protected:
    TwoMonitorsTest() { monitors = 2; }
};

// The same with a bar on each monitor.
TEST_P(TwoMonitorsTest, APictureCanBeShownOnEachMonitor) {
    start_programs();
    tell({"open", "one"});
    start(previews());
    for (const auto *color : {"#ff00ff", "#0000ff"}) {
        tell({"color", "one", color});
        const auto argb =
            0xff000000U | static_cast<std::uint32_t>(std::stoul(color + 1, nullptr, 16));
        expect_preview(0, argb, "HEADLESS-1");
        expect_preview(0, argb, "HEADLESS-2");
    }
    EXPECT_EQ(log(), "");
}

TEST_P(TwoMonitorsTest, PreviewsFollowTheMonitors) {
    start_programs();
    tell({"open", "one"});
    start(previews({}, R"(monitor = "HEADLESS-1",)"));
    expect_preview(0, blue);
    // The window may be on the other monitor, which goes away.
    for (int i = 0; i < 4; ++i) {
        desktop->set_monitor("HEADLESS-2", false);
        tell({"color", "one", i % 2 == 0 ? "#ff00ff" : "#0000ff"});
        expect_preview(0, i % 2 == 0 ? 0xffff00ff : blue);
        desktop->set_monitor("HEADLESS-2", true);
        tell({"color", "one", "#ffff00"});
        expect_preview(0, yellow);
    }
    EXPECT_EQ(log(), "");
}

TEST_P(EffectsTest, HiddenPreviewsLetGoOfTheDriver) {
    start_programs();
    tell({"open", "one"});
    start(previews("ui.defaults { gpu = { unload_after = 0, unload_after_at_most = 0 } }"));
    expect_preview(0, blue);
    for (const auto *color : {"#ff00ff", "#ffff00", "#0000ff"}) {
        call({"show", "false"});
        until([] { return !loaded(); });
        tell({"color", "one", color});
        call({"show", "true"});
        expect_preview(0, 0xff000000U | static_cast<std::uint32_t>(
                                            std::stoul(std::string(color).substr(1), nullptr, 16)));
    }
    EXPECT_EQ(log(), "");
}

// A shader and blur, each in a bar of its own.
constexpr const char *effects = R"(
    local minnow = require("minnow")
    local ui = require("minnow.ui")
    ui.defaults { gpu = { rest_after = 0.2, unload_after = 0, unload_after_at_most = 0 } }
    local state = minnow.state { shader = true, blur = true, color = "#00ff00" }
    ui.bar { id = "shader", height = 30, background = "#0000ff", content = function()
      return ui.shader { width = 100, height = 30, visible = function() return state.shader end,
        code = "uniform vec4 tint; vec4 color(vec2 position) { return tint; }",
        inputs = function() return { tint = state.color } end,
        fallback = { background = "#ff0000" } }
    end }
    ui.bar { id = "blur", height = 30, background = "#0000ff", content = function()
      return ui.box { width = 200, height = 30,
        ui.box { position = "absolute", left = 0, top = 0, width = 100, height = 30, background = "#ff0000" },
        ui.box { position = "absolute", left = 60, top = 0, width = 80, height = 30,
          blur = function() return state.blur and 8 or 0 end },
      }
    end }
    minnow.command("set", function(name, on) state[name] = on == "true" end)
    minnow.command("color", function(color) state.color = color end)
)";

TEST_P(TwoMonitorsTest, EffectsComeAndGo) {
    start(effects);
    const auto expect = [this](bool shader, std::uint32_t color, bool blur) {
        for (const char *monitor : {"HEADLESS-1", "HEADLESS-2"}) {
            expect_color(monitor, 50, 15, shader ? color : blue);
            expect_color(monitor, 99, 45, blur ? 0xff800080 : red);
            expect_color(monitor, 101, 45, blur ? 0xff6c0093 : blue);
            expect_color(monitor, 40, 45, red);
        }
    };
    expect(true, green, true);
    // The picture stays after the driver has gone.
    until([this] { return !loaded(); });
    expect(true, green, true);
    call({"color", "#ffff00"});
    expect(true, yellow, true);
    for (int i = 0; i < 3; ++i) {
        call({"set", "shader", "false"});
        expect(false, yellow, true);
        call({"set", "blur", "false"});
        expect(false, yellow, false);
        until([] { return !loaded(); });
        call({"set", "blur", "true"});
        call({"set", "shader", "true"});
        expect(true, yellow, true);
    }
    desktop->set_monitor("HEADLESS-2", true, 1.5);
    expect_color("HEADLESS-2", 75, 22, yellow);
    desktop->set_monitor("HEADLESS-2", false);
    until([] { return !ctl({"status"}).output.contains("HEADLESS-2"); });
    desktop->set_monitor("HEADLESS-2", true);
    expect(true, yellow, true);
    EXPECT_EQ(log(), "");
}

// Neither the previews in the shell nor those in its own config.
TEST_P(EffectsTest, TheLockScreenShowsNoWindows) {
    start_programs();
    tell({"open", "one"});
    start(previews());
    expect_preview(0, blue);
    const auto config = folder / "lock-config";
    std::filesystem::create_directories(config / "minnow");
    std::ofstream(config / "minnow" / "lock.lua") << R"(
        local ui = require("minnow.ui")
        local known, windows = pcall(require, "minnow.windows")
        ui.lock_screen { background = "#ffff00", content = function()
          return ui.box { width = 400, height = 72,
            ui.box { position = "absolute", left = 0, top = 0, width = 128, height = 72,
              background = "#00ff00", blur = 8, fallback = { background = "#ff0000" } },
            ui.shader { position = "absolute", left = 128, top = 0, width = 128, height = 72,
              code = "vec4 color(vec2 position) { return vec4(0, 1, 0, 1); }",
              fallback = { background = "#ff0000" } },
            ui.image { position = "absolute", left = 256, top = 0, width = 128, height = 72,
              source = known and windows.all[1] and windows.all[1].live_picture or "live:one",
              fallback = { background = "#ff0000" } },
          }
        end }
    )";
    setenv("XDG_CONFIG_HOME", config.c_str(), 1);
    setenv("MINNOW_TEST_AUTH", MINNOW_FAKE, 1);
    const int output = open((folder / "lock-log").c_str(), O_WRONLY | O_CREAT | O_CLOEXEC, 0600);
    const pid_t lock = spawn({MINNOW_LOCK}, output);
    close(output);
    expect_color("HEADLESS-1", 1200, 700, yellow);
    const auto picture = desktop->screenshot("HEADLESS-1");
    EXPECT_FALSE(std::ranges::contains(picture.pixels, blue)) << "a window is shown";
    EXPECT_FALSE(std::ranges::contains(picture.pixels, green)) << "an effect is shown";
    EXPECT_TRUE(std::ranges::contains(picture.pixels, red)) << "no fallback";
    // What changes behind it stays there.
    tell({"color", "one", "#ff00ff"});
    std::this_thread::sleep_for(300ms);
    EXPECT_FALSE(std::ranges::contains(desktop->screenshot("HEADLESS-1").pixels, 0xffff00ff));
    EXPECT_FALSE(has_driver(lock));
    std::istringstream children(
        (std::ostringstream() << std::ifstream("/proc/" + std::to_string(lock) + "/task/" +
                                               std::to_string(lock) + "/children")
                                     .rdbuf())
            .str());
    int screens = 0;
    for (pid_t child = 0; children >> child; ++screens) {
        EXPECT_FALSE(has_driver(child));
    }
    EXPECT_GT(screens, 0);
    kill(lock, SIGKILL);
    waitpid(lock, nullptr, 0);
    unsetenv("MINNOW_TEST_AUTH");
}

INSTANTIATE_TEST_SUITE_P(Compositor, EffectsTest, testing::Values("sway", "labwc"),
                         [](const auto &info) { return info.param; });
INSTANTIATE_TEST_SUITE_P(Compositor, TwoMonitorsTest, testing::Values("sway", "labwc"),
                         [](const auto &info) { return info.param; });

// These draw without OpenGL, so nobody can share pictures. Effects are copied, and there are
// no live pictures.
class CopiedEffectsTest : public EffectsTest {
  protected:
    CopiedEffectsTest() {
        drawing = Desktop::Drawing::cpu;
        monitors = std::string_view(GetParam()) == "niri" ? 1 : 2;
    }
};

// There is no picture, so the image shows nothing, and needs no fallback.
TEST_P(CopiedEffectsTest, ThereAreNoPreviews) {
    start_programs();
    tell({"open", "one"});
    start(previews());
    expect_windows(1);
    EXPECT_EQ(ctl({"call", "possible", "one"}).output, "false\n");
    expect_preview(0, black, first());
    EXPECT_FALSE(loaded());
#ifdef __SANITIZE_ADDRESS__
    // This Minnow keeps Mesa loaded for the leak checker, but not its own module.
    EXPECT_FALSE(has_driver(minnow, false));
#else
    EXPECT_FALSE(has_driver(minnow));
#endif
    EXPECT_EQ(log(), "");
}

TEST_P(CopiedEffectsTest, ShadersAndBlurAreShown) {
    start(effects);
    expect_color(first(), 50, 15, green);
    call({"color", "#ffff00"});
    expect_color(first(), 50, 15, yellow);
    expect_color(first(), 99, 45, 0xff800080);
    call({"set", "shader", "false"});
    expect_color(first(), 50, 15, blue);
    EXPECT_EQ(log(), "");
}

INSTANTIATE_TEST_SUITE_P(Compositor, CopiedEffectsTest, testing::Values("sway", "labwc", "niri"),
                         [](const auto &info) { return info.param; });

} // namespace
} // namespace minnow::test
