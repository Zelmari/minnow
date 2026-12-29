#include "desktop/modules.hpp"

#include "fixture.hpp"
#include "script/types.hpp"

namespace minnow::script {
namespace {

using desktop::Desktop;
using desktop::Feature;
using desktop::WorkspaceId;

class NoCompositor final : public Desktop::Backend {
  public:
    void start(Desktop::Part) override { ++parts; }
    void stop(Desktop::Part) noexcept override { --parts; }
    void focus(desktop::Window &window) override { log += "focus " + window.title + "\n"; }
    void close(desktop::Window &window) override { log += "close " + window.title + "\n"; }
    void set_minimized(desktop::Window &, bool on) override { note("minimized", on); }
    void set_maximized(desktop::Window &, bool on) override { note("maximized", on); }
    void set_fullscreen(desktop::Window &, bool on) override { note("fullscreen", on); }
    void move(desktop::Window &window, desktop::Workspace &workspace) override {
        log += "move " + window.title + " to " + workspace.name + "\n";
    }
    void activate(desktop::Workspace &workspace) override {
        log += "activate " + workspace.name + "\n";
    }
    int parts = 0;
    std::string log;

  private:
    void note(const char *what, bool on) { log += std::string(what) + (on ? " on\n" : " off\n"); }
};

class DesktopModulesTest : public ScriptTest {
  protected:
    void SetUp() override {
        ScriptTest::SetUp();
        model = std::make_unique<Desktop>(*loop);
        model->set_backend(&backend);
        for (int i = 0; i < static_cast<int>(Feature::count); ++i) {
            model->set_supported(static_cast<Feature>(i), true);
        }
        modules->provide(Windows_type, [this] { return make_windows(*model); });
        modules->provide(Workspaces_type, [this] { return make_workspaces(*model); });
    }
    void TearDown() override {
        engine.reset();
        modules.reset();
        Reactor::stop_unused_services();
        EXPECT_EQ(backend.parts, 0);
        EXPECT_EQ(Reactor::edges(), 0U);
        model.reset();
    }

    // Two workspaces on DP-1 and a hidden one, with a window on the first.
    void fill() {
        for (const auto *name : {"1", "2", "secret"}) {
            auto &workspace = model->add_workspace();
            model->set<&desktop::Workspace::name>(workspace, name);
            model->set<&desktop::Workspace::monitors>(workspace, std::vector<std::string>{"DP-1"});
            model->set<&desktop::Workspace::hidden>(workspace, *name == 's');
            workspaces.push_back(&workspace);
        }
        model->sort_workspaces({workspaces[0]->id, workspaces[1]->id, workspaces[2]->id});
        open("one", 0);
    }
    desktop::Window &open(const char *title, std::size_t workspace) {
        auto &window = model->add_window();
        model->set<&desktop::Window::title>(window, title);
        model->set<&desktop::Window::app_id>(window, "app");
        model->set_workspace(window, workspaces[workspace]->id);
        return window;
    }

    NoCompositor backend;
    std::unique_ptr<Desktop> model;
    std::vector<desktop::Workspace *> workspaces;
    const std::string begin = "local minnow = require('minnow')\n"
                              "local windows = require('minnow.windows')\n"
                              "local workspaces = require('minnow.workspaces')\n";
};

TEST_F(DesktopModulesTest, RequireStartsNothing) {
    ASSERT_TRUE(run(begin + "minnow.command('go', function() end)")) << all_problems();
    EXPECT_EQ(backend.parts, 0);
}

TEST_F(DesktopModulesTest, ListsFollowTheDesktop) {
    ASSERT_TRUE(run(begin + "minnow.watch(function()\n"
                            "  local text = ''\n"
                            "  for _, workspace in ipairs(workspaces.on('DP-1')) do\n"
                            "    text = text .. workspace.order .. '=' .. workspace.name .. ':'\n"
                            "    for _, window in ipairs(windows.on(workspace)) do\n"
                            "      assert(window.workspace == workspace)\n"
                            "      text = text .. ' ' .. window.title\n"
                            "    end\n"
                            "    text = text .. '; '\n"
                            "  end\n"
                            "  print(text)\n"
                            "end)\n"))
        << all_problems();
    fill();
    printed.clear();
    Reactor::run_effects();
    EXPECT_EQ(printed, "1=1: one; 2=2:; \n");
    ASSERT_TRUE(run(begin + "local on = workspaces.on\n"
                            "assert(#on { name = 'DP-1' } == #on('DP-1') and #on('DP-1') == 2)\n"
                            "assert(#on { name = 'DP-9' } == 0)\n"
                            "assert(not pcall(on, {}) and not pcall(on, 1))\n"))
        << all_problems();
    auto &two = open("two", 1);
    printed.clear();
    Reactor::run_effects();
    EXPECT_EQ(printed, "1=1: one; 2=2: two; \n");
    model->set_workspace(two, workspaces[0]->id);
    printed.clear();
    Reactor::run_effects();
    EXPECT_EQ(printed, "1=1: one two; 2=2:; \n");
    // Nothing of this is read.
    printed.clear();
    model->set<&desktop::Window::active>(two, true);
    model->set<&desktop::Workspace::urgent>(*workspaces[0], true);
    Reactor::run_effects();
    EXPECT_EQ(printed, "");
    EXPECT_EQ(all_problems(), "");
}

TEST_F(DesktopModulesTest, WindowsHaveAllTheirFields) {
    const auto hold = model->hold(Desktop::Part::details);
    fill();
    auto &parent = *model->windows().front();
    auto &window = open("dialog", 0);
    model->set<&desktop::Window::parent>(window, parent.id);
    model->set<&desktop::Window::active>(window, true);
    model->set<&desktop::Window::attention>(window, true);
    model->set<&desktop::Window::sandbox>(window, "org.example.App");
    model->set<&desktop::Window::monitors>(window, std::vector<std::string>{"DP-1", "DP-2"});
    ASSERT_TRUE(run(begin +
                    "local w = windows.active\n"
                    "print(w.title, w.app_id, w.workspace.name, table.concat(w.monitors, '+'))\n"
                    "print(w.active, w.minimized, w.maximized, w.fullscreen, w.attention)\n"
                    "print(w.sandbox, w.parent.title, w.parent.parent, w.parent.sandbox)\n"
                    "print(windows.all[2] == w, windows.available, workspaces.available)\n"
                    "print(w.workspace.active, w.workspace.urgent, #workspaces.all)"))
        << all_problems();
    EXPECT_EQ(printed, "dialog\tapp\t1\tDP-1+DP-2\ntrue\tfalse\tfalse\tfalse\ttrue\n"
                       "org.example.App\tone\tnil\tnil\ntrue\ttrue\ttrue\nfalse\tfalse\t3\n");
}

TEST_F(DesktopModulesTest, ALivePictureNeedsAnIdentifier) {
    const auto hold = model->hold(Desktop::Part::details);
    fill();
    auto &window = *model->windows()[0];
    ASSERT_TRUE(run(begin + "minnow.watch(function() print(windows.all[1].live_picture) end)"))
        << all_problems();
    EXPECT_EQ(std::exchange(printed, {}), "nil\n");
    model->set<&desktop::Window::identifier>(window, "abc");
    Reactor::run_effects();
    EXPECT_EQ(std::exchange(printed, {}), "window:abc\n");
    model->set_supported(Feature::live_picture, false);
    Reactor::run_effects();
    EXPECT_EQ(printed, "nil\n");
}

TEST_F(DesktopModulesTest, AStillPictureCanBeTakenAgain) {
    const auto hold = model->hold(Desktop::Part::details);
    fill();
    auto &window = *model->windows()[0];
    std::string wanted;
    const auto listener =
        model->on_picture_wanted.listen([&](const std::string &name) { wanted += name + " "; });
    ASSERT_TRUE(run(begin + "minnow.watch(function() print(windows.all[1].picture) end)\n"
                            "minnow.command('take', function() windows.all[1]:take_picture() end)\n"
                            "print(windows.supports('picture'))"))
        << all_problems();
    EXPECT_EQ(std::exchange(printed, {}), "nil\ntrue\n");
    // It is not known yet which one it is.
    EXPECT_TRUE(engine->run_command("take", {}));
    EXPECT_EQ(wanted, "");
    model->set<&desktop::Window::identifier>(window, "abc");
    Reactor::run_effects();
    EXPECT_EQ(std::exchange(printed, {}), "picture:abc\n");
    EXPECT_TRUE(engine->run_command("take", {}));
    EXPECT_EQ(wanted, "abc ");
    model->set_supported(Feature::picture, false);
    Reactor::run_effects();
    EXPECT_EQ(printed, "nil\n");
    EXPECT_EQ(message(begin + "windows.all[1]:take_picture()"),
              "This compositor cannot take pictures of windows");
}

TEST_F(DesktopModulesTest, ActionsReachTheCompositor) {
    const auto hold = model->hold(Desktop::Part::details);
    fill();
    ASSERT_TRUE(run(begin + "local w = windows.all[1]\n"
                            "w:focus() w.minimized = true w.maximized = false\n"
                            "w.fullscreen = true w:move_to(workspaces.all[2]) w:close()\n"
                            "workspaces.all[2]:activate()"))
        << all_problems();
    EXPECT_EQ(backend.log, "focus one\nminimized on\nmaximized off\nfullscreen on\n"
                           "move one to 2\nclose one\nactivate 2\n");
    model->set_supported(Feature::minimize, false);
    EXPECT_EQ(message(begin + "print(windows.supports('minimize'), windows.supports('move'))\n"
                              "windows.all[1].minimized = true"),
              "This compositor cannot minimize a window");
}

TEST_F(DesktopModulesTest, ClosedWindowsAnswerWithAnError) {
    const auto hold = model->hold(Desktop::Part::details);
    fill();
    ASSERT_TRUE(run(begin + "local w, last = windows.all[1], workspaces.all[2]\n"
                            "minnow.watch(function() print(w.exists, last.exists) end)\n"
                            "minnow.command('go', function() w:focus() end)\n"
                            "minnow.command('move', function() w:move_to(last) end)\n"
                            "minnow.command('on', function() return windows.on(last) end)\n"))
        << all_problems();
    EXPECT_EQ(printed, "true\ttrue\n");
    printed.clear();
    model->remove(*workspaces[1]);
    Reactor::run_effects();
    EXPECT_EQ(printed, "true\tfalse\n");
    EXPECT_NE(engine->run_command("on", {}).error().message.find("this workspace is gone"),
              std::string::npos);
    printed.clear();
    model->remove(*model->windows().front());
    Reactor::run_effects();
    EXPECT_EQ(printed, "false\tfalse\n");
    for (const auto *command : {"go", "move"}) {
        EXPECT_NE(engine->run_command(command, {}).error().message.find("this window is gone"),
                  std::string::npos);
    }
    EXPECT_EQ(backend.log, "");
}

TEST_F(DesktopModulesTest, EverythingGoesWithTheCompositor) {
    const auto hold = model->hold(Desktop::Part::details);
    fill();
    ASSERT_TRUE(run(begin + "local w = windows.all[1]\n"
                            "minnow.watch(function()\n"
                            "  print(windows.available, #windows.all, #workspaces.all, w.exists)\n"
                            "end)"))
        << all_problems();
    printed.clear();
    model->set_backend(nullptr);
    Reactor::run_effects();
    EXPECT_EQ(printed, "false\t0\t0\tfalse\n");
    EXPECT_EQ(all_problems(), "");
    model->set_backend(&backend);
}

} // namespace
} // namespace minnow::script
