#include "desktop/backend.hpp"
#include "desktop/window_picture.hpp"
#include "integration/compositor.hpp"
#include "wayland/window.hpp"

#include <algorithm>
#include <functional>
#include <gtest/gtest.h>
#include <memory>
#include <source_location>
#include <string>
#include <vector>

namespace minnow::desktop {
namespace {

using namespace std::chrono_literals;
using test::RealCompositor;
using Names = std::vector<std::string>;

// A window of one color.
class App final : public wayland::WindowOwner {
  public:
    App(wayland::Connection &connection, std::string title, std::string app_id)
        : options_{.title = std::move(title), .app_id = std::move(app_id), .size = {200, 100}},
          window(connection, *this, options_) {
        EXPECT_TRUE(window.show());
    }
    void rename(std::string title) {
        options_.title = std::move(title);
        EXPECT_TRUE(window.change(options_));
    }

  private:
    void prepare(wayland::Changes &changes) override { changes.solid = 0xff336699; }
    void paint(const wayland::Frame &) override {}
    void close_requested() override { window.hide(); }
    wayland::Toplevel::Options options_;

  public:
    wayland::Toplevel window;
};

// Reads everything, as a taskbar would.
class Taskbar final : public Effect {
  public:
    struct Entry {
        WindowId id;
        std::string title, app_id, workspace, identifier;
        Names monitors;
        bool active, minimized, maximized, fullscreen, attention;
    };
    struct Place {
        WorkspaceId id;
        std::string name;
        Names monitors, windows;
        std::uint32_t order;
        bool active, urgent;
    };

    explicit Taskbar(Desktop &desktop) : desktop_(desktop) {}

    const Entry *find(std::string_view title) const {
        const auto place = std::ranges::find(windows, title, &Entry::title);
        return place == windows.end() ? nullptr : &*place;
    }
    std::string workspace_of(std::string_view title) const {
        const auto *entry = find(title);
        return entry ? entry->workspace : "no window";
    }
    const Place *place(std::string_view name) const {
        const auto found = std::ranges::find(workspaces, name, &Place::name);
        return found == workspaces.end() ? nullptr : &*found;
    }
    Names workspace_names() const {
        Names names;
        for (const auto &workspace : workspaces) {
            names.push_back(workspace.name);
        }
        return names;
    }
    std::string active() const {
        const auto found = std::ranges::find(windows, true, &Entry::active);
        return found == windows.end() ? "none" : found->title;
    }

    std::vector<Entry> windows;
    std::vector<Place> workspaces;
    int runs = 0;

  protected:
    void run() override {
        ++runs;
        windows.clear();
        workspaces.clear();
        for (const auto &window : desktop_.windows()) {
            auto &w = *window;
            auto *workspace = desktop_.workspace(desktop_.get<&Window::workspace>(w));
            windows.push_back(
                {w.id, desktop_.get<&Window::title>(w), desktop_.get<&Window::app_id>(w),
                 workspace ? desktop_.get<&Workspace::name>(*workspace) : "unknown",
                 desktop_.get<&Window::identifier>(w), desktop_.get<&Window::monitors>(w),
                 desktop_.get<&Window::active>(w), desktop_.get<&Window::minimized>(w),
                 desktop_.get<&Window::maximized>(w), desktop_.get<&Window::fullscreen>(w),
                 desktop_.get<&Window::attention>(w)});
        }
        for (const auto &workspace : desktop_.workspaces()) {
            auto &w = *workspace;
            Names titles;
            for (const auto id : desktop_.get<&Workspace::windows>(w)) {
                if (auto *window = desktop_.window(id)) {
                    titles.push_back(desktop_.get<&Window::title>(*window));
                }
            }
            workspaces.push_back(
                {w.id, desktop_.get<&Workspace::name>(w), desktop_.get<&Workspace::monitors>(w),
                 titles, desktop_.get<&Workspace::order>(w), desktop_.get<&Workspace::active>(w),
                 desktop_.get<&Workspace::urgent>(w)});
        }
    }

  private:
    Desktop &desktop_;
};

class DesktopTest : public testing::Test {
  protected:
    void TearDown() override {
        if (HasFailure()) {
            std::fprintf(stderr, "%s\n", compositor.log().c_str());
        }
        scope.clear();
        backend.reset();
        opened.clear();
        apps.reset();
        bar.reset();
    }

    void connect() {
        auto connect = [&] {
            return wayland::Connection::connect(*loop, compositor.socket().c_str());
        };
        auto first = connect(), second = connect();
        ASSERT_TRUE(first && second);
        bar = std::move(*first);
        apps = std::move(*second);
        until([&] { return bar->ready() && apps->ready(); });
        backend = std::make_unique<WaylandBackend>(
            desktop, *bar, [this](const char *name) { return compositor.variable(name); });
    }
    void until(const std::function<bool()> &condition,
               std::source_location caller = std::source_location::current()) {
        const auto deadline = Loop::Clock::now() + 20s;
        while (!condition()) {
            ASSERT_LT(Loop::Clock::now(), deadline) << "nothing happened in line " << caller.line();
            loop->turn(20ms);
        }
    }
    void run_for(std::chrono::milliseconds time) {
        const auto end = Loop::Clock::now() + time;
        while (Loop::Clock::now() < end) {
            loop->turn(10ms);
        }
    }
    App &open(const char *title, const char *app_id = "app") {
        return *opened.emplace_back(std::make_unique<App>(*apps, title, app_id));
    }
    // Opens a window and waits until the taskbar has it.
    App &open_and_wait(const char *title, const char *app_id = "app") {
        auto &app = open(title, app_id);
        until([&] { return taskbar->find(title) != nullptr; });
        return app;
    }
    void close(App &app) {
        std::erase_if(opened, [&](const auto &other) { return other.get() == &app; });
    }
    void show_taskbar() { taskbar = &scope.add<Taskbar>(desktop); }
    void check_picture(const char *title) {
        auto *window = desktop.window(taskbar->find(title)->id);
        ASSERT_NE(window, nullptr);
        WindowPicture picture(desktop, *loop, *window);
        ASSERT_TRUE(picture.take(50, 40));
        const Source::Hold hold(picture);
        until([&] { return !picture.name().empty(); });
        const auto pixels = Picture::find(picture.name())->content().pixels;
        EXPECT_TRUE(pixels->width == 50 || pixels->height == 40);
        EXPECT_LE(pixels->width, 50);
        EXPECT_LE(pixels->height, 40);
        const auto middle =
            static_cast<std::size_t>(pixels->width) * static_cast<std::size_t>(pixels->height / 2) +
            static_cast<std::size_t>(pixels->width / 2);
        EXPECT_EQ(pixels->data.at(middle), 0xff336699) << title;
    }
    std::vector<bool> supported() {
        std::vector<bool> result;
        for (int i = 0; i < static_cast<int>(Feature::count); ++i) {
            result.push_back(desktop.supports(static_cast<Feature>(i)));
        }
        return result;
    }

    std::unique_ptr<Loop> loop = std::move(*Loop::create());
    Reactor reactor{*loop};
    RealCompositor outer, compositor;
    std::unique_ptr<wayland::Connection> bar, apps;
    Desktop desktop{*loop};
    std::unique_ptr<WaylandBackend> backend;
    std::vector<std::unique_ptr<App>> opened;
    Scope scope;
    Taskbar *taskbar = nullptr;
};

class SwayTest : public DesktopTest {
  protected:
    void SetUp() override {
        if (!RealCompositor::installed("sway")) {
            GTEST_SKIP() << "sway is not installed";
        }
        ASSERT_TRUE(compositor.start_sway("workspace 1\n")) << compositor.log();
        connect();
    }
    void sway(const std::string &command) {
        EXPECT_TRUE(compositor.run({"swaymsg", "--", command})) << command;
    }
};

TEST_F(SwayTest, WindowsAndTheirWorkspaces) {
    show_taskbar();
    until([&] { return taskbar->place("1") != nullptr; });
    EXPECT_TRUE(taskbar->place("1")->active);
    EXPECT_EQ(taskbar->place("1")->monitors, Names{"HEADLESS-1"});

    auto &one = open_and_wait("one", "app.one");
    open_and_wait("two", "app.two");
    until([&] {
        return taskbar->active() == "two" && taskbar->place("1")->windows == Names{"one", "two"};
    });
    EXPECT_EQ(taskbar->find("one")->app_id, "app.one");
    EXPECT_EQ(taskbar->find("one")->monitors, Names{"HEADLESS-1"});
    EXPECT_FALSE(taskbar->find("one")->identifier.empty());

    one.rename("uno");
    until([&] { return taskbar->find("uno") != nullptr; });
    EXPECT_EQ(taskbar->find("one"), nullptr);

    // A new workspace comes with the move.
    sway("[title=uno] move container to workspace 2");
    until([&] { return taskbar->workspace_of("uno") == "2"; });
    EXPECT_EQ(taskbar->place("1")->windows, Names{"two"});
    EXPECT_EQ(taskbar->workspace_names(), (Names{"1", "2"}));

    close(one);
    until([&] { return taskbar->find("uno") == nullptr && taskbar->place("2") == nullptr; });
    EXPECT_EQ(taskbar->windows.size(), 1U);
}

TEST_F(SwayTest, Actions) {
    show_taskbar();
    open_and_wait("one");
    open_and_wait("two");
    until([&] { return taskbar->active() == "two" && taskbar->workspace_of("two") == "1"; });
    const auto one = taskbar->find("one")->id, two = taskbar->find("two")->id;

    EXPECT_TRUE(desktop.focus(one));
    until([&] { return taskbar->active() == "one"; });
    EXPECT_TRUE(desktop.set_fullscreen(one, true));
    until([&] { return taskbar->find("one")->fullscreen; });
    EXPECT_TRUE(desktop.set_fullscreen(one, false));
    until([&] { return !taskbar->find("one")->fullscreen; });
    EXPECT_FALSE(desktop.set_minimized(one, true));

    // Moving does not follow the window.
    sway("workspace 3");
    until([&] { return taskbar->place("3") && taskbar->place("3")->active; });
    const auto third = taskbar->place("3")->id, first = taskbar->place("1")->id;
    EXPECT_TRUE(desktop.move(one, third));
    until([&] { return taskbar->workspace_of("one") == "3"; });
    EXPECT_TRUE(taskbar->place("3")->active);
    EXPECT_EQ(taskbar->workspace_of("two"), "1");

    EXPECT_TRUE(desktop.activate(first));
    until([&] { return taskbar->place("1")->active; });
    EXPECT_TRUE(desktop.close(two));
    until([&] { return taskbar->find("two") == nullptr; });
    EXPECT_FALSE(desktop.close(two));
}

TEST_F(SwayTest, EqualWindowsAreNeverMixedUp) {
    // Nothing tells these apart until one of them changes.
    for (int i = 0; i < 4; ++i) {
        open("same");
    }
    run_for(300ms);
    show_taskbar();
    until([&] { return taskbar->windows.size() == 4; });
    run_for(500ms);
    for (const auto &window : taskbar->windows) {
        EXPECT_EQ(window.workspace, "unknown");
        EXPECT_EQ(window.identifier, "");
    }
    opened[1]->rename("special");
    until([&] { return taskbar->workspace_of("special") == "1"; });
    sway("[title=special] move container to workspace 7");
    until([&] { return taskbar->workspace_of("special") == "7"; });
    EXPECT_EQ(taskbar->workspace_of("same"), "unknown");
    // A window that opens now is the only new one.
    const auto known = [&] {
        return std::ranges::count(taskbar->windows, "1", &Taskbar::Entry::workspace);
    };
    open("same");
    until([&] { return known() == 1; });
}

TEST_F(SwayTest, ScratchpadAndAttention) {
    show_taskbar();
    open_and_wait("one");
    open_and_wait("two");
    until([&] { return taskbar->workspace_of("one") == "1"; });
    sway("[title=one] move scratchpad");
    until([&] { return taskbar->workspace_of("one") == "unknown"; });
    // Sway reports nothing to its socket when this shows the window.
    sway("[title=one] scratchpad show");
    until([&] { return taskbar->workspace_of("one") == "1"; });

    sway("[title=two] focus");
    sway("workspace 2");
    sway("[title=two] urgent enable");
    until([&] { return taskbar->find("two")->attention; });
    until([&] { return taskbar->place("1")->urgent; });
    sway("workspace 1");
    until([&] { return !taskbar->find("two")->attention; });
}

TEST_F(SwayTest, WorkspacesAreInTheOrderOfTheirNumbers) {
    show_taskbar();
    for (const auto *command : {"workspace mail", "workspace 10", "workspace \"2: web\""}) {
        open_and_wait(command);
        sway(command);
    }
    open_and_wait("last");
    until([&] { return taskbar->workspace_names() == Names({"1", "2: web", "10", "mail"}); });
    EXPECT_EQ(taskbar->place("mail")->order, 4U);
}

TEST_F(SwayTest, MonitorsComeAndGo) {
    show_taskbar();
    open_and_wait("one");
    ASSERT_TRUE(compositor.run({"swaymsg", "create_output"}));
    // Its workspace can come before its name.
    until([&] {
        return taskbar->place("2") && taskbar->place("2")->monitors == Names{"HEADLESS-2"};
    });
    EXPECT_EQ(taskbar->place("2")->order, 1U);
    sway("[title=one] move container to workspace 2");
    until([&] { return taskbar->find("one")->monitors == Names{"HEADLESS-2"}; });
    sway("output HEADLESS-2 unplug");
    until([&] { return taskbar->find("one")->monitors != Names{"HEADLESS-2"}; });
    until([&] {
        return std::ranges::all_of(taskbar->workspaces, [](const auto &workspace) {
            return workspace.monitors == Names{"HEADLESS-1"};
        });
    });
}

TEST_F(SwayTest, PicturesOfWindows) {
    show_taskbar();
    sway("layout tabbed");
    open_and_wait("hidden");
    open_and_wait("shown");
    check_picture("hidden");
    check_picture("shown");
}

TEST_F(SwayTest, NothingRunsBeforeAndAfterReading) {
    open("one");
    run_for(200ms);
    const auto quiet = [&] {
        const auto start = Loop::Clock::now();
        loop->turn(400ms);
        return Loop::Clock::now() - start >= 400ms;
    };
    EXPECT_TRUE(quiet());
    show_taskbar();
    until([&] { return taskbar->workspace_of("one") == "1"; });
    run_for(300ms);
    EXPECT_TRUE(quiet());
    scope.clear();
    Reactor::stop_unused_services();
    run_for(200ms);
    // Nobody hears about this any more.
    open("two");
    run_for(200ms);
    EXPECT_TRUE(quiet());
    // Everything is there again for the next reader.
    show_taskbar();
    until([&] { return taskbar->workspace_of("two") == "1"; });
}

TEST_F(SwayTest, CompositorDies) {
    show_taskbar();
    open_and_wait("one");
    until([&] { return taskbar->workspace_of("one") == "1"; });
    bool lost = false;
    const auto listener = bar->on_lost.listen([&](const Error &) { lost = true; });
    compositor.kill();
    until([&] { return lost && taskbar->windows.empty() && taskbar->workspaces.empty(); });
    EXPECT_FALSE(desktop.supports(Feature::windows));
    // It leaves nothing that keeps the loop busy.
    run_for(300ms);
    const auto start = Loop::Clock::now();
    loop->turn(500ms);
    EXPECT_GE(Loop::Clock::now() - start, 500ms);
}

class LabwcTest : public DesktopTest {
  protected:
    void SetUp() override {
        if (!RealCompositor::installed("labwc")) {
            GTEST_SKIP() << "labwc is not installed";
        }
        ASSERT_TRUE(compositor.start_labwc(
            "<?xml version=\"1.0\"?><labwc_config><desktops><names><name>first</name>"
            "<name>second</name></names></desktops></labwc_config>"))
            << compositor.log();
        connect();
    }
};

TEST_F(LabwcTest, WorksWithoutASocket) {
    show_taskbar();
    until([&] { return taskbar->workspace_names() == Names({"first", "second"}); });
    EXPECT_TRUE(taskbar->place("first")->active);
    auto &one = open_and_wait("one");
    open_and_wait("two");
    until([&] { return taskbar->active() == "two" && !taskbar->find("one")->identifier.empty(); });
    EXPECT_EQ(taskbar->workspace_of("one"), "unknown");
    EXPECT_FALSE(desktop.supports(Feature::window_workspace));
    EXPECT_FALSE(desktop.supports(Feature::attention));
    EXPECT_FALSE(desktop.move(taskbar->find("one")->id, taskbar->place("second")->id));
    one.rename("uno");
    until([&] { return taskbar->find("uno") != nullptr; });

    const auto two = taskbar->find("two")->id;
    EXPECT_TRUE(desktop.set_minimized(two, true));
    until([&] { return taskbar->find("two")->minimized; });
    EXPECT_TRUE(desktop.focus(two));
    until([&] { return !taskbar->find("two")->minimized && taskbar->active() == "two"; });
    EXPECT_TRUE(desktop.set_maximized(two, true));
    until([&] { return taskbar->find("two")->maximized; });
    EXPECT_TRUE(desktop.activate(taskbar->place("second")->id));
    until([&] { return taskbar->place("second")->active; });
    EXPECT_TRUE(desktop.close(two));
    until([&] { return taskbar->windows.size() == 1; });
}

TEST_F(LabwcTest, PicturesOfWindows) {
    show_taskbar();
    open_and_wait("one");
    open_and_wait("two");
    check_picture("one");
    check_picture("two");
}

class NiriTest : public DesktopTest {
  protected:
    void SetUp() override {
        if (!RealCompositor::installed("niri") || !RealCompositor::installed("sway")) {
            GTEST_SKIP() << "niri or sway is not installed";
        }
        ASSERT_TRUE(outer.start_sway()) << outer.log();
        ASSERT_TRUE(compositor.start_niri(outer, "workspace \"chat\"\n")) << compositor.log();
        // niri inherits the variables of the compositor around it.
        compositor.variables["SWAYSOCK"] = outer.variable("SWAYSOCK");
        connect();
    }
};

TEST_F(NiriTest, WindowsAndTheirWorkspaces) {
    show_taskbar();
    until([&] { return taskbar->workspaces.size() == 2; });
    EXPECT_EQ(taskbar->workspace_names(), (Names{"chat", "2"}));
    EXPECT_EQ(supported(), (std::vector<bool>{true, true, false, true, true, true, true, false,
                                              true, true, true, true, false}));
    auto &one = open_and_wait("one");
    open_and_wait("two");
    until([&] { return taskbar->active() == "two" && taskbar->workspace_of("two") == "chat"; });
    one.rename("uno");
    until([&] { return taskbar->find("uno") != nullptr; });

    const auto uno = taskbar->find("uno")->id;
    EXPECT_TRUE(desktop.move(uno, taskbar->place("2")->id));
    until([&] { return taskbar->workspace_of("uno") == "2"; });
    EXPECT_TRUE(taskbar->place("chat")->active);
    EXPECT_TRUE(desktop.focus(uno));
    until([&] { return taskbar->active() == "uno" && taskbar->place("2")->active; });
    EXPECT_TRUE(desktop.activate(taskbar->place("chat")->id));
    until([&] { return taskbar->place("chat")->active; });
    EXPECT_TRUE(desktop.close(uno));
    until([&] { return taskbar->find("uno") == nullptr; });

    compositor.kill();
    until([&] { return taskbar->windows.empty(); });
}

} // namespace
} // namespace minnow::desktop
