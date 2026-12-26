#include "desktop/desktop.hpp"

#include <functional>
#include <gtest/gtest.h>
#include <memory>
#include <string>
#include <vector>

namespace minnow::desktop {
namespace {

using namespace std::chrono_literals;

class FakeBackend final : public Desktop::Backend {
  public:
    explicit FakeBackend(Desktop &desktop) : desktop(desktop) {}

    void start(Desktop::Part part) override {
        log += "+" + std::to_string(static_cast<int>(part));
        if (on_start) {
            on_start(part);
        }
    }
    void stop(Desktop::Part part) noexcept override {
        log += "-" + std::to_string(static_cast<int>(part));
    }
    void focus(Window &window) override { log += "focus " + window.title; }
    void close(Window &window) override { log += "close " + window.title; }
    void set_minimized(Window &window, bool on) override { act("minimize", window, on); }
    void set_maximized(Window &window, bool on) override { act("maximize", window, on); }
    void set_fullscreen(Window &window, bool on) override { act("fullscreen", window, on); }
    void move(Window &window, Workspace &workspace) override {
        log += "move " + window.title + " to " + workspace.name;
    }
    void activate(Workspace &workspace) override { log += "activate " + workspace.name; }
    Result<std::shared_ptr<void>> take_picture(Window &, int, int, Desktop::PictureTaken) override {
        return failure("no camera");
    }

    Desktop &desktop;
    std::function<void(Desktop::Part)> on_start;
    std::string log;

  private:
    void act(const char *name, const Window &window, bool on) {
        log += std::string(name) + (on ? " on " : " off ") + window.title;
    }
};

// Counts how often what it reads has changed.
class Reader final : public Effect {
  public:
    explicit Reader(std::function<void()> read) : read_(std::move(read)) {}
    int runs = 0;

  protected:
    void run() override {
        ++runs;
        read_();
    }

  private:
    std::function<void()> read_;
};

class DesktopTest : public testing::Test {
  protected:
    DesktopTest() { desktop.set_backend(&backend); }
    ~DesktopTest() override {
        scope.clear();
        desktop.set_backend(nullptr);
    }

    Window &open(const char *title) {
        auto &window = desktop.add_window();
        desktop.set<&Window::title>(window, title);
        return window;
    }
    Workspace &create(const char *name) {
        auto &workspace = desktop.add_workspace();
        desktop.set<&Workspace::name>(workspace, name);
        return workspace;
    }
    Reader &reader(std::function<void()> read) { return scope.add<Reader>(std::move(read)); }

    std::unique_ptr<Loop> loop = std::move(*Loop::create());
    Reactor reactor{*loop};
    Desktop desktop{*loop};
    FakeBackend backend{desktop};
    Scope scope;
};

TEST_F(DesktopTest, StartsWhatIsReadAndStopsItAfterwards) {
    EXPECT_EQ(backend.log, "");
    EXPECT_FALSE(desktop.supports(Feature::windows));
    EXPECT_EQ(backend.log, "");
    auto &windows = reader([&] { desktop.windows(); });
    EXPECT_EQ(backend.log, "+0");
    auto &workspaces = reader([&] { desktop.workspaces(); });
    EXPECT_EQ(backend.log, "+0+1");

    scope.remove(windows);
    Reactor::stop_unused_services();
    EXPECT_EQ(backend.log, "+0+1-0");
    scope.remove(workspaces);
    Reactor::stop_unused_services();
    EXPECT_EQ(backend.log, "+0+1-0-1");
}

TEST_F(DesktopTest, DetailsNeedTheOtherParts) {
    backend.on_start = [&](Desktop::Part part) {
        if (part == Desktop::Part::windows) {
            open("a");
        }
    };
    auto &details = reader([&] {
        for (const auto &window : desktop.windows()) {
            desktop.get<&Window::workspace>(*window);
        }
    });
    EXPECT_EQ(backend.log, "+0+1+2");
    scope.remove(details);
    Reactor::stop_unused_services();
    EXPECT_EQ(backend.log.substr(0, 8), "+0+1+2-2");
    EXPECT_EQ(backend.log.size(), 12U);
    // Looking starts it again, this time without a window.
    backend.on_start = nullptr;
    EXPECT_TRUE(desktop.windows().empty());
}

TEST_F(DesktopTest, ReadersRunOnceForAllThatChanged) {
    const auto hold = desktop.hold(Desktop::Part::windows);
    auto &a = open("a");
    auto &b = open("b");
    auto &both = reader([&] {
        desktop.get<&Window::active>(a);
        desktop.get<&Window::fullscreen>(a);
    });
    auto &other = reader([&] { desktop.get<&Window::active>(b); });
    auto &list = reader([&] { desktop.windows(); });
    desktop.set<&Window::active>(a, true);
    desktop.set<&Window::fullscreen>(a, true);
    desktop.set<&Window::maximized>(b, true);
    EXPECT_EQ(both.runs, 1);
    Reactor::run_effects();
    EXPECT_EQ(both.runs, 2);
    EXPECT_EQ(other.runs, 1);
    EXPECT_EQ(list.runs, 1);

    desktop.set<&Window::active>(a, true);
    Reactor::run_effects();
    EXPECT_EQ(both.runs, 2);

    open("c");
    open("d");
    Reactor::run_effects();
    EXPECT_EQ(list.runs, 2);
}

TEST_F(DesktopTest, IdOfSomethingGoneFindsNothing) {
    const auto windows = desktop.hold(Desktop::Part::windows);
    const auto workspaces = desktop.hold(Desktop::Part::workspaces);
    auto &a = open("a");
    const auto id = a.id;
    const auto b = open("b").id;
    const auto workspace = create("1").id;
    EXPECT_EQ(desktop.window(id), &a);
    desktop.remove(a);
    desktop.remove(*desktop.workspace(workspace));
    EXPECT_EQ(desktop.window(id), nullptr);
    EXPECT_EQ(desktop.workspace(workspace), nullptr);
    EXPECT_EQ(desktop.window(WindowId::none), nullptr);
    EXPECT_EQ(desktop.window(b)->title, "b");
    EXPECT_NE(open("c").id, id);
    EXPECT_EQ(desktop.window(id), nullptr);
}

TEST_F(DesktopTest, WhoeverAskedForAnIdHearsWhenItIsGone) {
    const auto windows = desktop.hold(Desktop::Part::windows);
    const auto workspaces = desktop.hold(Desktop::Part::workspaces);
    const auto window = open("a").id;
    const auto workspace = create("1").id;
    bool there = false;
    auto &read = reader([&] { there = desktop.window(window) && desktop.workspace(workspace); });
    EXPECT_TRUE(there);
    // Others that come are none of its business.
    const auto other = open("b").id;
    Reactor::run_effects();
    EXPECT_EQ(read.runs, 1);
    desktop.remove(*desktop.window(window));
    Reactor::run_effects();
    EXPECT_FALSE(there);
    auto &second = reader([&] { there = desktop.workspace(workspace) != nullptr; });
    desktop.remove(*desktop.workspace(workspace));
    Reactor::run_effects();
    EXPECT_FALSE(there);
    EXPECT_EQ(second.runs, 2);
    // Someone can also keep the window itself.
    auto &title = reader([&] {
        if (auto *found = desktop.window(other)) {
            desktop.get<&Window::title>(*found);
        }
    });
    desktop.remove(*desktop.window(other));
    Reactor::run_effects();
    EXPECT_EQ(title.runs, 2);
}

TEST_F(DesktopTest, ActiveWindowIsKnown) {
    const auto hold = desktop.hold(Desktop::Part::windows);
    auto &a = open("a");
    auto &b = open("b");
    std::string active;
    auto &read = reader([&] {
        const auto *window = desktop.active_window();
        active = window ? window->title : "none";
    });
    EXPECT_EQ(active, "none");
    // Compositors report the new one before or after the old one.
    desktop.set<&Window::active>(a, true);
    desktop.set<&Window::active>(b, true);
    desktop.set<&Window::active>(a, false);
    Reactor::run_effects();
    EXPECT_EQ(active, "b");
    EXPECT_EQ(read.runs, 2);
    desktop.remove(b);
    Reactor::run_effects();
    EXPECT_EQ(active, "none");
}

TEST_F(DesktopTest, ClosingAParentOrphansItsDialogs) {
    const auto hold = desktop.hold(Desktop::Part::windows);
    auto &parent = open("parent");
    auto &dialog = open("dialog");
    desktop.set<&Window::parent>(dialog, parent.id);
    auto &read = reader([&] { desktop.get<&Window::parent>(dialog); });
    desktop.remove(parent);
    Reactor::run_effects();
    EXPECT_EQ(dialog.parent, WindowId::none);
    EXPECT_EQ(read.runs, 2);
}

TEST_F(DesktopTest, WorkspacesKnowTheirWindows) {
    const auto hold = desktop.hold(Desktop::Part::details);
    auto &a = open("a");
    auto &b = open("b");
    auto &one = create("1");
    auto &two = create("2");
    const auto count = [&](Workspace &workspace) {
        return desktop.get<&Workspace::windows>(workspace).size();
    };
    auto &read = reader([&] { count(two); });
    desktop.set_workspace(b, one.id);
    desktop.set_workspace(a, one.id);
    EXPECT_EQ(one.windows, (std::vector{a.id, b.id}));
    Reactor::run_effects();
    EXPECT_EQ(read.runs, 1);
    desktop.set_workspace(a, two.id);
    Reactor::run_effects();
    EXPECT_EQ(read.runs, 2);
    EXPECT_EQ(one.windows, (std::vector{b.id}));
    EXPECT_EQ(two.windows, (std::vector{a.id}));

    desktop.remove(a);
    EXPECT_TRUE(two.windows.empty());
    desktop.remove(one);
    EXPECT_EQ(b.workspace, WorkspaceId::none);
}

TEST_F(DesktopTest, StoppingTheDetailsForgetsThem) {
    const auto windows = desktop.hold(Desktop::Part::windows);
    const auto workspaces = desktop.hold(Desktop::Part::workspaces);
    auto &window = open("a");
    auto &workspace = create("1");
    auto details = desktop.hold(Desktop::Part::details);
    desktop.set_workspace(window, workspace.id);
    desktop.set<&Window::attention>(window, true);
    desktop.set<&Window::sandbox>(window, "org.example.App");
    desktop.set<&Window::identifier>(window, "abc");
    details = {};
    Reactor::stop_unused_services();
    EXPECT_EQ(window.workspace, WorkspaceId::none);
    EXPECT_FALSE(window.attention);
    EXPECT_EQ(window.sandbox, "");
    EXPECT_EQ(window.identifier, "");
    EXPECT_TRUE(workspace.windows.empty());
    EXPECT_EQ(window.title, "a");
}

TEST_F(DesktopTest, SortsAndNumbersWorkspacesPerMonitor) {
    const auto hold = desktop.hold(Desktop::Part::workspaces);
    auto &c = create("c");
    auto &a = create("a");
    auto &b = create("b");
    desktop.set<&Workspace::monitors>(a, std::vector<std::string>{"DP-1"});
    desktop.set<&Workspace::monitors>(b, std::vector<std::string>{"DP-1"});
    desktop.set<&Workspace::monitors>(c, std::vector<std::string>{"DP-2"});
    auto &read = reader([&] { desktop.workspaces(); });
    desktop.sort_workspaces({a.id, b.id, c.id});
    Reactor::run_effects();
    EXPECT_EQ(read.runs, 2);
    ASSERT_EQ(desktop.workspaces().size(), 3U);
    EXPECT_EQ(desktop.workspaces()[0].get(), &a);
    EXPECT_EQ(desktop.workspaces()[2].get(), &c);
    EXPECT_EQ(a.order, 1U);
    EXPECT_EQ(b.order, 2U);
    EXPECT_EQ(c.order, 1U);
    desktop.sort_workspaces({a.id, b.id, c.id});
    Reactor::run_effects();
    EXPECT_EQ(read.runs, 2);
}

TEST_F(DesktopTest, ActionsReachTheBackendOrExplainWhyNot) {
    const auto hold = desktop.hold(Desktop::Part::details);
    const auto window = open("a").id;
    const auto workspace = create("1").id;
    backend.log.clear();
    EXPECT_EQ(desktop.focus(window).error().message, "This compositor cannot focus a window");
    EXPECT_EQ(desktop.activate(workspace).error().message,
              "This compositor cannot switch workspaces");
    for (const auto feature : {Feature::focus, Feature::minimize, Feature::maximize,
                               Feature::fullscreen, Feature::move_window, Feature::activate}) {
        desktop.set_supported(feature, true);
    }
    EXPECT_TRUE(desktop.focus(window));
    EXPECT_TRUE(desktop.close(window));
    EXPECT_TRUE(desktop.set_minimized(window, true));
    EXPECT_TRUE(desktop.set_maximized(window, false));
    EXPECT_TRUE(desktop.set_fullscreen(window, true));
    EXPECT_TRUE(desktop.move(window, workspace));
    EXPECT_TRUE(desktop.activate(workspace));
    EXPECT_EQ(backend.log, "focus aclose aminimize on amaximize off afullscreen on amove a to "
                           "1activate 1");
    desktop.remove(*desktop.window(window));
    EXPECT_EQ(desktop.focus(window).error().message, "This window is closed");
    EXPECT_EQ(desktop.move(window, workspace).error().message, "This window is closed");
    EXPECT_EQ(desktop.activate(WorkspaceId{999}).error().message,
              "This workspace no longer exists");
}

TEST_F(DesktopTest, ActionsAreNotRemembered) {
    const auto hold = desktop.hold(Desktop::Part::windows);
    const auto window = open("a").id;
    auto &acting = reader([&] { (void)desktop.focus(window); });
    desktop.set_supported(Feature::focus, true);
    open("b");
    Reactor::run_effects();
    EXPECT_EQ(acting.runs, 1);
    auto &asking = reader([&] { desktop.supports(Feature::focus); });
    desktop.set_supported(Feature::focus, false);
    desktop.set_supported(Feature::minimize, true);
    Reactor::run_effects();
    EXPECT_EQ(asking.runs, 2);
}

TEST_F(DesktopTest, MovingAWindowStartsTheDetails) {
    const auto windows = desktop.hold(Desktop::Part::windows);
    const auto workspaces = desktop.hold(Desktop::Part::workspaces);
    const auto window = open("a").id;
    const auto workspace = create("1").id;
    desktop.set_supported(Feature::move_window, true);
    backend.log.clear();
    EXPECT_TRUE(desktop.move(window, workspace));
    EXPECT_EQ(backend.log, "+2move a to 1");
    Reactor::stop_unused_services();
    EXPECT_EQ(backend.log, "+2move a to 1-2");
}

TEST_F(DesktopTest, LosingTheBackendRemovesEverything) {
    const auto hold = desktop.hold(Desktop::Part::details);
    const auto window = open("a").id;
    create("1");
    desktop.set_supported(Feature::focus, true);
    std::size_t count = 9;
    auto &read = reader([&] { count = desktop.windows().size() + desktop.workspaces().size(); });
    EXPECT_EQ(count, 2U);
    backend.log.clear();
    desktop.set_backend(nullptr);
    EXPECT_EQ(backend.log, "-2-1-0");
    Reactor::run_effects();
    EXPECT_EQ(read.runs, 2);
    EXPECT_EQ(count, 0U);
    EXPECT_FALSE(desktop.supports(Feature::focus));
    EXPECT_FALSE(desktop.focus(window));
    // Whoever still reads gets the data of the next one.
    desktop.set_backend(&backend);
    EXPECT_EQ(backend.log, "-2-1-0+0+1+2");
}

class TitleTest : public DesktopTest {
  protected:
    void run_for(std::chrono::milliseconds time, const std::function<void()> &step) {
        const auto end = Loop::Clock::now() + time;
        while (Loop::Clock::now() < end) {
            step();
            loop->turn(1ms);
        }
    }
    void until(const std::function<bool()> &condition) {
        const auto deadline = Loop::Clock::now() + 10s;
        while (!condition()) {
            ASSERT_LT(Loop::Clock::now(), deadline);
            loop->turn(20ms);
        }
    }
};

TEST_F(TitleTest, FloodIsReportedTenTimesASecondAndTheLastOneAlways) {
    const auto hold = desktop.hold(Desktop::Part::windows);
    auto &window = open("0");
    std::string seen;
    auto &read = reader([&] { seen = desktop.get<&Window::title>(window); });
    int count = 0;
    const auto start = Loop::Clock::now();
    run_for(450ms, [&] { desktop.set<&Window::title>(window, std::to_string(++count)); });
    until([&] { return seen == std::to_string(count); });
    const auto took = Loop::Clock::now() - start;
    EXPECT_GE(read.runs, 3);
    EXPECT_LE(read.runs - 1, took / Desktop::text_pause + 1);
}

TEST_F(TitleTest, NobodyWaitsForTheFirstChange) {
    const auto hold = desktop.hold(Desktop::Part::windows);
    auto &window = open("0");
    std::string seen;
    reader([&] { seen = desktop.get<&Window::title>(window); });
    desktop.set<&Window::title>(window, "1");
    Reactor::run_effects();
    EXPECT_EQ(seen, "1");
    // This one comes too soon, but other changes are told at once.
    bool active = false;
    reader([&] { active = desktop.get<&Window::active>(window); });
    desktop.set<&Window::title>(window, "2");
    desktop.set<&Window::active>(window, true);
    Reactor::run_effects();
    EXPECT_EQ(seen, "1");
    EXPECT_TRUE(active);
    until([&] { return seen == "2"; });
}

TEST_F(TitleTest, TitlesNobodyReadsSetNoTimer) {
    const auto hold = desktop.hold(Desktop::Part::windows);
    auto &window = open("0");
    reader([&] { desktop.windows(); });
    loop->turn(0ms);
    desktop.set<&Window::title>(window, "1");
    desktop.set<&Window::title>(window, "2");
    const auto start = Loop::Clock::now();
    loop->turn(250ms);
    EXPECT_GE(Loop::Clock::now() - start, 250ms);
}

} // namespace
} // namespace minnow::desktop
