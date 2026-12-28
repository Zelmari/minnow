#include "base/loop.hpp"
#include "base/session.hpp"
#include "support/desktop.hpp"
#include "support/drives.hpp"
#include "support/owner.hpp"
#include "support/slow_folder.hpp"
#include "wayland/connection.hpp"

#include <algorithm>
#include <array>
#include <chrono>
#include <csignal>
#include <cstdlib>
#include <fcntl.h>
#include <filesystem>
#include <fstream>
#include <gtest/gtest.h>
#include <linux/input-event-codes.h>
#include <map>
#include <poll.h>
#include <set>
#include <source_location>
#include <stdexcept>
#include <sys/resource.h>
#include <sys/wait.h>
#include <unistd.h>
#include <utility>
#include <vector>

// The real program on a real compositor. Only the program that checks passwords
// is replaced, see fake_auth.cpp.

namespace minnow::lock {
namespace {

using namespace std::chrono_literals;

constexpr std::uint32_t green = 0xff00ff00;
constexpr std::uint32_t red_text = 0xffff8078, orange_text = 0xffffc85a;
constexpr const char *usual = "hPassword: |read|expect secret|y|exit 0";

// How somebody starts it.
struct Launch {
    std::vector<std::string> options{};
    bool unread = false; // it writes messages into a pipe that nobody reads
    int ready = 0;       // the number for --ready-fd, or any
    int unlock = -1;     // for --unlock-fd, as its standard input
    std::vector<std::pair<std::string, std::string>> environment{};
    rlim_t files = 1024, most_files = 4096; // how many may be open
};

// A minnow-lock in its own process.
class Program {
  public:
    Program(const test::Desktop &desktop, const std::string &auth, Launch how = {}) {
        auto &options = how.options;
        log_ = desktop.folder() / "lock-log";
        int ready[2];
        if (pipe2(ready, O_CLOEXEC | O_NONBLOCK) != 0) {
            throw std::runtime_error("cannot create a pipe");
        }
        options.insert(options.begin(), MINNOW_LOCK);
        const int number = how.ready > 0 ? how.ready : ready[1];
        options.insert(options.end(), {"--ready-fd", std::to_string(number)});
        std::array<int, 2> messages{-1, -1};
        if (how.unread && pipe2(messages.data(), O_CLOEXEC) != 0) {
            throw std::runtime_error("cannot create a pipe");
        }
        process_ = fork();
        if (process_ == 0) {
            setpgid(0, 0);
            setenv("WAYLAND_DISPLAY", desktop.socket(), 1);
            setenv("XDG_RUNTIME_DIR", desktop.folder().c_str(), 1);
            setenv("MINNOW_TEST_AUTH", auth.c_str(), 1);
            setenv("MINNOW_IMAGE", MINNOW_IMAGE, 1);
            setenv("XDG_CONFIG_HOME", desktop.folder().c_str(), 1);
            const int log = open(log_.c_str(), O_WRONLY | O_CREAT | O_APPEND, 0600);
            dup2(log, 1);
            dup2(how.unread ? messages[1] : log, 2);
            if (number == ready[1]) {
                fcntl(number, F_SETFD, 0);
            } else {
                dup2(ready[1], number);
            }
            if (how.unlock >= 0) {
                dup2(how.unlock, 0);
            }
            for (const auto &[name, value] : how.environment) {
                setenv(name.c_str(), value.c_str(), 1);
            }
            std::vector<char *> arguments;
            for (auto &option : options) {
                arguments.push_back(option.data());
            }
            arguments.push_back(nullptr);
            const rlimit files{.rlim_cur = how.files, .rlim_max = how.most_files};
            setrlimit(RLIMIT_NOFILE, &files);
            execv(MINNOW_LOCK, arguments.data());
            _exit(127);
        }
        setpgid(process_, process_);
        close(ready[1]);
        ready_ = ready[0];
        close(messages[1]);
        messages_ = messages[0];
    }
    ~Program() {
        kill(-process_, SIGKILL);
        for (const pid_t helper : screens()) {
            kill(helper, SIGKILL);
        }
        if (!code_) {
            waitpid(process_, nullptr, 0);
        }
        close(ready_);
        close(messages_);
    }
    Program(const Program &) = delete;
    Program &operator=(const Program &) = delete;

    // What came through the descriptor for --ready-fd so far.
    const std::string &told() {
        char byte = 0;
        ssize_t size = 0;
        while ((size = read(ready_, &byte, 1)) == 1) {
            told_ += byte;
        }
        let_go_ = size == 0;
        return told_;
    }
    bool locked() { return told().contains('\n'); }
    // Nobody holds on to the descriptor, for those who read until its end.
    bool let_go() {
        told();
        return let_go_;
    }
    // The exit code, or 1000 and the signal.
    std::optional<int> ended() {
        int status = 0;
        if (!code_ && waitpid(process_, &status, WNOHANG) == process_) {
            code_ = WIFEXITED(status) ? WEXITSTATUS(status) : 1000 + WTERMSIG(status);
        }
        return code_;
    }
    // The processes that show the lock screen, without the one that watches them.
    std::set<pid_t> screens() const {
        std::ifstream children("/proc/" + std::to_string(process_) + "/task/" +
                               std::to_string(process_) + "/children");
        std::set<pid_t> result;
        for (pid_t child = 0; children >> child;) {
            result.insert(child);
        }
        return result;
    }
    pid_t process() const { return process_; }
    std::string log() const {
        std::ifstream file(log_);
        return {std::istreambuf_iterator<char>(file), {}};
    }

  private:
    pid_t process_ = -1;
    int ready_ = -1, messages_ = -1;
    std::string told_;
    bool let_go_ = false;
    std::optional<int> code_;
    std::filesystem::path log_;
};

class LockTest : public ::testing::TestWithParam<const char *> {
  protected:
    void SetUp() override {
        desktop = test::Desktop::start(GetParam(), 2);
        if (desktop == nullptr) {
            GTEST_SKIP() << GetParam() << " is not installed";
        }
        desktop->add_keyboard();
        auto connected = wayland::Connection::connect(*loop, desktop->socket());
        ASSERT_TRUE(connected) << connected.error().message;
        connection = std::move(*connected);
        until([&] { return connection->ready() && connection->monitors().size() == 2; });
        // Something private, with the keyboard.
        for (const char *monitor : {"HEADLESS-1", "HEADLESS-2"}) {
            auto &owner = owners[monitor];
            auto window = std::make_unique<wayland::LayerWindow>(
                *connection, owner,
                wayland::LayerWindow::Options{
                    .name = "private",
                    .monitor = monitor,
                    .layer = wayland::Layer::overlay,
                    .anchors = {.top = true, .bottom = true, .left = true, .right = true},
                    .keyboard = wayland::KeyboardMode::exclusive});
            owner.window = window.get();
            owner.background = green;
            ASSERT_TRUE(window->show());
            windows.push_back(std::move(window));
        }
        until([&] { return shows(green, "HEADLESS-1") && shows(green, "HEADLESS-2"); });
        check(usual);
    }
    // For find_lock().
    void look_at_the_desktop() const {
        setenv("XDG_RUNTIME_DIR", desktop->folder().c_str(), 1);
        setenv("WAYLAND_DISPLAY", desktop->socket(), 1);
    }
    void TearDown() override {
        unsetenv("WAYLAND_DISPLAY");
        if (HasFailure() && program) {
            std::printf("minnow-lock said:\n%s\n", program->log().c_str());
        }
    }

    void until(const std::function<bool()> &condition,
               std::source_location caller = std::source_location::current()) {
        const auto deadline = Loop::Clock::now() + 30s;
        while (!condition()) {
            if (Loop::Clock::now() > deadline) {
                throw std::runtime_error("nothing happened in line " +
                                         std::to_string(caller.line()));
            }
            loop->turn(20ms);
        }
    }
    void pass(Loop::Duration time) {
        const auto end = Loop::Clock::now() + time;
        while (Loop::Clock::now() < end) {
            loop->turn(10ms);
        }
    }
    // What minnow-auth does from now on.
    void check(const std::string &steps) {
        const auto file = desktop->folder() / "auth.new";
        std::ofstream(file) << "#!/bin/sh\nMINNOW_FAKE_AUTH='" << steps << "' exec " MINNOW_FAKE
                            << "\n";
        std::filesystem::permissions(file, std::filesystem::perms::owner_all);
        std::filesystem::rename(file, auth());
    }
    // Writes a lock.lua.
    void configure(const std::string &text) const {
        std::filesystem::create_directory(desktop->folder() / "minnow");
        std::ofstream(desktop->folder() / "minnow/lock.lua")
            << "local ui = require('minnow.ui')\n"
               "local lock_screen = require('minnow.lock_screen')\n"
            << text;
    }
    std::string auth() const { return desktop->folder() / "auth"; }
    Program &start(Launch how = {}) {
        program = std::make_unique<Program>(*desktop, auth(), std::move(how));
        return *program;
    }
    Program &lock(Launch how = {}) {
        start(std::move(how));
        until([&] { return program->locked() || program->ended(); });
        EXPECT_FALSE(program->ended()) << program->log();
        return *program;
    }
    bool shows(std::uint32_t color, const std::string &monitor) const {
        const auto picture = desktop->screenshot(monitor);
        return std::ranges::count(picture.pixels, color) > 600 * 1000;
    }
    // How many pixels have a color, on the second monitor.
    long count(std::uint32_t color) const {
        return std::ranges::count(desktop->screenshot("HEADLESS-2").pixels, color);
    }
    // Where the built-in look says what the keyboard does.
    std::vector<std::uint32_t> keyboard_line() const {
        const auto picture = desktop->screenshot("HEADLESS-2");
        const auto row = [&](int y) {
            return picture.pixels.begin() + std::ptrdiff_t{y} * picture.width;
        };
        return {row(375), row(405)};
    }
    // The built-in look without its clock, which can change at any time.
    std::vector<std::uint32_t> below_clock() const {
        const auto picture = desktop->screenshot("HEADLESS-1");
        return {picture.pixels.begin() + std::ptrdiff_t{300} * picture.width, picture.pixels.end()};
    }
    // How many characters its entry shows. The cursor is higher than the dots.
    int dots() const {
        const auto picture = desktop->screenshot("HEADLESS-1");
        int result = 0;
        bool inside = false;
        for (int x = 480; x < 800; ++x) {
            const bool dot = picture.at(x, 340) == 0xffffffff && picture.at(x, 334) != 0xffffffff;
            result += dot && !inside ? 1 : 0;
            inside = dot;
        }
        return result;
    }
    bool hidden(const std::string &monitor) const {
        return std::ranges::count(desktop->screenshot(monitor).pixels, green) == 0;
    }
    // No pixel of the desktop may be left, on any monitor.
    void expect_hidden(const std::vector<std::string> &monitors = {"HEADLESS-1", "HEADLESS-2"}) {
        for (const auto &monitor : monitors) {
            EXPECT_TRUE(hidden(monitor)) << monitor;
        }
    }
    // Which monitors show the lock screen itself, not only a color of the compositor.
    bool shows_lock(const std::string &monitor) const {
        const auto picture = desktop->screenshot(monitor);
        const std::set<std::uint32_t> colors(picture.pixels.begin(), picture.pixels.end());
        return std::ranges::count(picture.pixels, 0xff101218) > 400 * 1000 && colors.size() > 10;
    }
    void enter(const std::string &password) {
        desktop->type(password);
        desktop->tap(KEY_ENTER);
    }
    void expect_unlocked() {
        until([&] { return program->ended().has_value(); });
        EXPECT_EQ(program->ended(), 0) << program->log();
        until([&] { return shows(green, "HEADLESS-1") && shows(green, "HEADLESS-2"); });
    }
    std::size_t keys_seen() {
        std::size_t result = 0;
        for (const auto &[name, owner] : owners) {
            result += owner.keys.size();
        }
        return result;
    }

    // Gives the action the folder of a drive that is gone.
    void without_answers(const std::function<void(const std::string &drive)> &action) {
        const auto files = desktop->folder() / "drives";
        testing::with_drives(files, [&](testing::Drives &drives) {
            std::filesystem::create_directory(files / "real");
            testing::SlowFolder folder(drives.connection.get(), files / "real");
            folder.hang();
            action(drives.dead);
            folder.go_on();
            program.reset();
        });
    }

    std::unique_ptr<Loop> loop = std::move(*Loop::create());
    std::unique_ptr<test::Desktop> desktop;
    std::unique_ptr<wayland::Connection> connection;
    std::map<std::string, wayland::Owner> owners;
    std::vector<std::unique_ptr<wayland::LayerWindow>> windows;
    std::unique_ptr<Program> program;
};

TEST_P(LockTest, HidesEverythingUntilThePasswordIsRight) {
    desktop->type("a");
    until([&] { return keys_seen() > 0; });
    const auto before = keys_seen();
    lock();
    until([&] { return program->let_go(); });
    expect_hidden();
    until([&] { return shows_lock("HEADLESS-1") && shows_lock("HEADLESS-2"); });
    enter("wrong");
    until([&] { return count(red_text) > 20; });
    enter("secret");
    expect_unlocked();
    // Keys that were still down may be announced again, but nothing was typed there.
    EXPECT_LE(keys_seen(), before + 2);
}

TEST_P(LockTest, ShowsCapsLockAndTheLayout) {
    lock();
    until([&] { return shows_lock("HEADLESS-2"); });
    const auto english = keyboard_line();
    desktop->tap(KEY_CAPSLOCK);
    until([&] { return count(orange_text) > 4; });
    desktop->tap(KEY_CAPSLOCK);
    until([&] { return keyboard_line() == english; });
    desktop->use_layout(1);
    until([&] { return keyboard_line() != english; });
    EXPECT_EQ(count(orange_text), 0);
    // On the German layout, this key is a z. The dots cannot say so, the check can.
    check("hPassword: |read|expect z|y|exit 0");
    desktop->tap(KEY_Y);
    desktop->tap(KEY_ENTER);
    expect_unlocked();
}

TEST_P(LockTest, StaysLockedWhateverHappensToTheCheck) {
    lock();
    for (const char *steps : {"die", "y|die", "y|exit 1", "hPassword: |die", "exit 0", ""}) {
        check(steps);
        desktop->type("x");
        until([&] { return count(red_text) == 0; });
        desktop->tap(KEY_ENTER);
        until([&] { return count(red_text) > 20; });
        expect_hidden();
        ASSERT_FALSE(program->ended()) << steps;
    }
    // The program disappears.
    std::filesystem::remove(auth());
    desktop->type("x");
    until([&] { return count(red_text) == 0; });
    desktop->tap(KEY_ENTER);
    until([&] { return count(red_text) > 20; });
    expect_hidden();
    // It never answers. Escape ends the check.
    check("hPassword: |hang");
    enter("secret");
    until([&] { return count(red_text) == 0; });
    pass(200ms);
    expect_hidden();
    EXPECT_FALSE(program->ended());
    desktop->tap(KEY_ESC);
    check(usual);
    enter("secret");
    expect_unlocked();
}

// PAM makes everybody wait after a wrong password, so that nobody can try many.
TEST_P(LockTest, EscapeDoesNotSkipTheDelayOfPam) {
    const auto pam = desktop->folder() / "pam";
    std::filesystem::create_directory(pam);
    std::ofstream(pam / "minnow-lock")
        << "auth optional pam_faildelay.so delay=2000000\n"
           "auth required " MINNOW_PAM_ACTOR " [ask=Password: ] expect=secret\n";
    const auto file = desktop->folder() / "auth.new";
    std::ofstream(file) << "#!/bin/sh\nMINNOW_TEST_PAM='" << pam.string()
                        << "' exec " MINNOW_REAL_AUTH "\n";
    std::filesystem::permissions(file, std::filesystem::perms::owner_all);
    std::filesystem::rename(file, auth());
    lock();
    const auto start = Loop::Clock::now();
    enter("wrong");
    pass(300ms);
    desktop->tap(KEY_ESC);
    enter("secret");
    expect_unlocked();
    // PAM varies the two seconds by up to a half.
    EXPECT_GE(Loop::Clock::now() - start, 1s);
}

TEST_P(LockTest, DoesNotLockWithoutAWayBack) {
    std::filesystem::remove(auth());
    start();
    until([&] { return program->ended().has_value(); });
    EXPECT_EQ(program->ended(), 1);
    EXPECT_FALSE(program->locked());
    EXPECT_TRUE(shows(green, "HEADLESS-1"));
}

TEST_P(LockTest, ComesBackWhenItCrashes) {
    lock();
    until([&] { return shows_lock("HEADLESS-2"); });
    for (const int signal : {SIGKILL, SIGTERM, SIGSEGV}) {
        const auto before = program->screens();
        ASSERT_EQ(before.size(), 1U);
        kill(*before.begin(), signal);
        until([&] {
            expect_hidden();
            const auto now = program->screens();
            return now.size() == 1 && now != before && shows_lock("HEADLESS-1") &&
                   shows_lock("HEADLESS-2");
        });
    }
    enter("wrong");
    until([&] { return count(red_text) > 20; });
    enter("secret");
    expect_unlocked();
}

TEST_P(LockTest, AnotherOneCanTakeOver) {
    lock();
    const auto helper = *program->screens().begin();
    kill(program->process(), SIGKILL);
    until([&] { return program->ended().has_value(); });
    // Without the one that watches it, it still works.
    until([&] { return shows_lock("HEADLESS-2"); });
    kill(helper, SIGKILL);
    until([&] { return !shows_lock("HEADLESS-1") && !shows_lock("HEADLESS-2"); });
    pass(200ms);
    expect_hidden();
    desktop->type("x");
    EXPECT_EQ(keys_seen(), 0U);
    lock();
    expect_hidden();
    until([&] { return shows_lock("HEADLESS-1") && shows_lock("HEADLESS-2"); });
    enter("secret");
    expect_unlocked();
}

TEST_P(LockTest, CannotBeInterrupted) {
    lock();
    for (const int signal : {SIGINT, SIGHUP, SIGQUIT, SIGPIPE}) {
        kill(-program->process(), signal);
    }
    pass(200ms);
    expect_hidden();
    EXPECT_FALSE(program->ended());
    enter("secret");
    expect_unlocked();
}

TEST_P(LockTest, CoversMonitorsThatComeAndGo) {
    lock();
    until([&] { return shows_lock("HEADLESS-1") && shows_lock("HEADLESS-2"); });
    desktop->type("se");
    desktop->set_monitor("HEADLESS-1", false);
    until([&] { return connection->monitors().size() == 1; });
    expect_hidden({"HEADLESS-2"});
    until([&] { return shows_lock("HEADLESS-2"); });
    // Long enough to get the keyboard back, which sway takes away.
    pass(1000ms);
    desktop->type("cr");
    desktop->set_monitor("HEADLESS-1", true, 2);
    until([&] { return connection->monitors().size() == 2; });
    until([&] {
        expect_hidden();
        return shows_lock("HEADLESS-1") && shows_lock("HEADLESS-2");
    });
    // The keyboard follows, and what was typed is still there.
    desktop->set_monitor("HEADLESS-2", false);
    until([&] { return connection->monitors().size() == 1; });
    pass(1000ms);
    until([&] { return shows_lock("HEADLESS-1"); });
    enter("et");
    until([&] { return program->ended().has_value(); });
    EXPECT_EQ(program->ended(), 0) << program->log();
}

TEST_P(LockTest, SurvivesWithoutAnyMonitor) {
    lock();
    desktop->set_monitor("HEADLESS-1", false);
    desktop->set_monitor("HEADLESS-2", false);
    until([&] { return connection->monitors().empty(); });
    pass(200ms);
    EXPECT_FALSE(program->ended());
    desktop->set_monitor("HEADLESS-1", true);
    desktop->set_monitor("HEADLESS-2", true);
    until([&] { return connection->monitors().size() == 2; });
    until([&] {
        expect_hidden();
        return shows_lock("HEADLESS-1") && shows_lock("HEADLESS-2");
    });
    enter("secret");
    until([&] { return program->ended().has_value(); });
    EXPECT_EQ(program->ended(), 0) << program->log();
}

TEST_P(LockTest, ASecondOneIsRefused) {
    lock();
    until([&] { return shows_lock("HEADLESS-2"); });
    {
        Program second(*desktop, auth());
        until([&] { return second.ended().has_value(); });
        EXPECT_EQ(second.ended(), 3);
        EXPECT_FALSE(second.locked());
    }
    until([&] { return shows_lock("HEADLESS-1") && shows_lock("HEADLESS-2"); });
    enter("secret");
    expect_unlocked();
}

// Only for whoever started it, and also after a crash.
TEST_P(LockTest, UnlocksWhenItsStarterSaysSo) {
    for (const bool crash : {false, true}) {
        int ends[2];
        ASSERT_EQ(pipe2(ends, O_CLOEXEC), 0);
        start({.options = {"--unlock-fd", "0"}, .unlock = ends[0]});
        close(ends[0]);
        until([&] { return program->locked() || program->ended(); });
        ASSERT_FALSE(program->ended()) << program->log();
        if (crash) {
            kill(*program->screens().begin(), SIGKILL);
        }
        ASSERT_EQ(write(ends[1], "\n", 1), 1);
        expect_unlocked();
        close(ends[1]);
    }
}

TEST_P(LockTest, StaysLockedWhenItsStarterEnds) {
    int ends[2];
    ASSERT_EQ(pipe2(ends, O_CLOEXEC), 0);
    start({.options = {"--unlock-fd", "0"}, .unlock = ends[0]});
    close(ends[0]);
    until([&] { return program->locked() || program->ended(); });
    close(ends[1]);
    until([&] { return shows_lock("HEADLESS-1") && shows_lock("HEADLESS-2"); });
    pass(300ms);
    EXPECT_FALSE(program->ended()) << program->log();
    expect_hidden();
    enter("secret");
    expect_unlocked();
}

TEST_P(LockTest, OthersCanSeeThatItIsLocked) {
    look_at_the_desktop();
    EXPECT_FALSE(find_lock());
    lock();
    const auto seen = find_lock();
    EXPECT_TRUE(seen);
    kill(*program->screens().begin(), SIGKILL); // it comes back
    until([&] { return shows_lock("HEADLESS-1") && shows_lock("HEADLESS-2"); });
    EXPECT_TRUE(find_lock());
    enter("secret");
    expect_unlocked();
    pollfd item{.fd = seen.end.get(), .events = POLLIN, .revents = 0};
    EXPECT_EQ(poll(&item, 1, 0), 1);
    EXPECT_FALSE(find_lock());
}

TEST_P(LockTest, ReturnsOnceTheDesktopIsHidden) {
    start({.options = {"--background"}});
    until([&] { return program->ended().has_value(); });
    EXPECT_EQ(program->ended(), 0) << program->log();
    EXPECT_TRUE(program->locked());
    until([&] { return program->let_go(); });
    expect_hidden();
    until([&] { return shows_lock("HEADLESS-1") && shows_lock("HEADLESS-2"); });

    Program second(*desktop, auth(), {.options = {"--background"}});
    until([&] { return second.ended().has_value(); });
    EXPECT_EQ(second.ended(), 3);

    enter("secret");
    until([&] { return shows(green, "HEADLESS-1") && shows(green, "HEADLESS-2"); });
}

TEST_P(LockTest, ThePointerDoesNothing) {
    lock();
    until([&] { return shows_lock("HEADLESS-1") && shows_lock("HEADLESS-2"); });
    desktop->type("sec");
    until([&] { return dots() == 3; });
    const auto before = below_clock();
    // Over the entry, where another program has a menu, a selection or a tooltip.
    desktop->move_pointer(505, 340);
    for (const std::uint32_t button : {BTN_LEFT, BTN_RIGHT, BTN_MIDDLE}) {
        desktop->press(button, true);
        desktop->move_pointer(560, 341);
        desktop->press(button, false);
    }
    desktop->scroll(15, 1);
    pass(1200ms);
    until([&] { return below_clock() == before; });
    enter("ret");
    expect_unlocked();
}

TEST_P(LockTest, EndsWithTheCompositor) {
    if (GetParam() != std::string_view("sway")) {
        GTEST_SKIP() << "takes 20 seconds, and is the same everywhere";
    }
    look_at_the_desktop();
    lock();
    EXPECT_TRUE(find_lock());
    desktop->signal(SIGKILL);
    until([&] { return !find_lock(); });
    EXPECT_FALSE(program->ended()) << "a new desktop is not locked, even while it still tries";
    until([&] { return program->ended().has_value(); });
    EXPECT_NE(program->ended(), 0);
}

TEST_P(LockTest, LooksAsTheConfigSays) {
    configure(R"(
        ui.lock_screen { align = "center", justify = "center", content = function(monitor)
            return ui.box {
                ui.image { source = "wall.svg", width = monitor.width, height = monitor.height,
                           fit = "cover" },
                ui.box { width = 200, height = 100, background = function()
                    return lock_screen.problem and "#ff0000" or "#0000ff" end },
                ui.entry { width = 200 },
            }
        end })");
    std::ofstream(desktop->folder() / "minnow/wall.svg")
        << R"(<svg xmlns="http://www.w3.org/2000/svg" width="100" height="100">)"
           R"(<rect width="100" height="100" fill="#ffff00"/></svg>)";
    lock();
    until([&] { return shows(0xffffff00, "HEADLESS-1") && shows(0xffffff00, "HEADLESS-2"); });
    EXPECT_GT(count(0xff0000ff), 10 * 1000);
    enter("wrong");
    until([&] { return count(0xffff0000) > 10 * 1000; });
    // After a crash it looks plain, because the config may be the reason.
    kill(*program->screens().begin(), SIGKILL);
    until([&] { return shows_lock("HEADLESS-1") && shows_lock("HEADLESS-2"); });
    enter("secret");
    expect_unlocked();
}

TEST_P(LockTest, NobodySeesTheDesktopThroughAConfig) {
    for (const std::string background :
         {"", "background = '#ff000000',", "background = '#ff000080',"}) {
        configure("ui.lock_screen { " + background +
                  " content = function() return ui.row {} end }");
        lock();
        for (const char *monitor : {"HEADLESS-1", "HEADLESS-2"}) {
            const auto picture = desktop->screenshot(monitor);
            EXPECT_EQ(
                std::ranges::count_if(picture.pixels,
                                      [](std::uint32_t pixel) { return (pixel & 0xff00) != 0; }),
                0)
                << monitor << " " << background;
        }
        enter("secret");
        expect_unlocked();
    }
}

TEST_P(LockTest, AConfigCannotKeepItBusy) {
    // Each of these is stopped after a second, but together they are too much.
    configure(R"(
        ui.lock_screen { content = function()
            local texts = {}
            for i = 1, 60 do
                texts[i] = ui.text { function() while lock_screen.typed > 2 do end return "" end }
            end
            texts[61] = ui.box { width = 200, height = 200, background = function()
                return lock_screen.layout and "#0000ff" or "#ff0000" end }
            return ui.column(texts)
        end })");
    lock();
    const auto before = program->screens();
    until([&] { return count(0xff0000ff) > 10 * 1000; }); // It has the keyboard.
    desktop->type("abc");
    until([&] {
        expect_hidden();
        const auto now = program->screens();
        return now.size() == 1 && now != before && shows_lock("HEADLESS-1");
    });
    enter("secret");
    expect_unlocked();
}

// A look that opens files and never closes them leaves none for the pictures of the
// windows and for minnow-auth.
TEST_P(LockTest, AConfigCannotUseUpAllFiles) {
#ifdef __SANITIZE_ADDRESS__
    GTEST_SKIP() << "The sanitizer needs files too, and ends the program without them";
#endif
    configure(R"(
        local files = {}
        ui.lock_screen { content = function()
            return ui.box { width = 200, height = 200, background = function()
                if lock_screen.typed < 3 then return "#ffff00" end
                for i = 1, 300 do
                    files[i] = io.open(")" +
              auth() + R"(")
                end
                return "#0000ff" end }
        end })");
    lock({.files = 256});
    until([&] { return count(0xffffff00) > 10 * 1000; });
    const auto before = program->screens();
    desktop->type("sec");
    until([&] { return shows_lock("HEADLESS-1") && shows_lock("HEADLESS-2"); });
    EXPECT_EQ(program->screens(), before) << "what was typed is still there";
    enter("ret");
    expect_unlocked();
}

TEST_P(LockTest, NeedsEnoughFiles) {
    start({.files = 24, .most_files = 24});
    until([&] { return program->ended().has_value(); });
    EXPECT_EQ(program->ended(), 1);
    EXPECT_TRUE(shows(green, "HEADLESS-1")) << "nobody could unlock it";
    lock({.files = 24});
    enter("secret");
    expect_unlocked();
}

// Whoever started it may hang, and then nobody reads what the config prints.
TEST_P(LockTest, NeverWaitsForAReader) {
    configure(R"(
        local text = ("x"):rep(1000)
        local function flood() for i = 1, 200 do print(text) end end
        flood()
        ui.lock_screen { content = function()
            return ui.box { width = 200, height = 200, background = function()
                if lock_screen.typed > 2 then flood() return "#0000ff" end
                return "#ffff00" end }
        end })");
    lock({.unread = true});
    expect_hidden();
    until([&] { return count(0xffffff00) > 10 * 1000; });
    const auto before = program->screens();
    desktop->type("sec");
    until([&] { return count(0xff0000ff) > 10 * 1000; });
    EXPECT_EQ(program->screens(), before);
    enter("ret");
    expect_unlocked();
}

// A network drive that is gone never answers, and whoever waits for it cannot be
// ended, not even with SIGKILL.
TEST_P(LockTest, WorksWithoutADriveThatDoesNotAnswer) {
    const auto files = desktop->folder() / "drives";
    configure("ui.lock_screen { content = function() return ui.row {} end }");
    const auto config = desktop->folder() / "minnow/lock.lua";
    testing::with_drives(files, [&](testing::Drives &drives) {
        std::filesystem::create_directory(files / "real");
        std::filesystem::rename(config, files / "real/lock.lua");
        std::filesystem::create_symlink(drives.dead + "/lock.lua", config);
        testing::SlowFolder folder(drives.connection.get(), files / "real");
        folder.hang();
        const auto start = Loop::Clock::now();
        this->start();
        until([&] { return hidden("HEADLESS-1") && hidden("HEADLESS-2"); });
        EXPECT_LT(Loop::Clock::now() - start, 4s) << "it is hidden while the config loads";
        until([&] { return program->locked(); });
        until([&] {
            expect_hidden();
            return shows_lock("HEADLESS-1") && shows_lock("HEADLESS-2");
        });
        EXPECT_GE(folder.waiting(), 1U);
        enter("secret");
        until([&] { return program->ended().has_value(); });
        EXPECT_EQ(program->ended(), 0) << program->log();
        folder.go_on();

        // This time it answers until somebody types.
        std::filesystem::remove(config);
        configure(R"(
            local file = assert(io.open(")" +
                  drives.dead + R"(/large"))
            ui.lock_screen { background = "#0000ff", content = function()
                return ui.text { function()
                    if lock_screen.typed > 2 then file:seek("end", -10) return file:read(5) end
                    return ""
                end }
            end })");
        std::ofstream(files / "real/large") << std::string(std::size_t{8} << 20, 'x');
        lock();
        until([&] { return shows(0xff0000ff, "HEADLESS-1"); });
        folder.hang();
        desktop->type("abc");
        until([&] {
            expect_hidden();
            return shows_lock("HEADLESS-1") && shows_lock("HEADLESS-2");
        });
        enter("secret");
        until([&] { return program->ended().has_value(); });
        EXPECT_EQ(program->ended(), 0) << program->log();
        folder.go_on();
        program.reset();
    });
}

// The plain look needs fonts and compose sequences, and the user may have some too.
TEST_P(LockTest, WorksWithoutTheFontsOfTheUser) {
    without_answers([&](const std::string &drive) {
        lock({.environment = {{"XDG_DATA_HOME", drive}}});
        until([&] {
            expect_hidden();
            return shows_lock("HEADLESS-1") && shows_lock("HEADLESS-2");
        });
        enter("secret");
        until([&] { return program->ended().has_value(); });
        EXPECT_EQ(program->ended(), 0) << program->log();
    });
}

TEST_P(LockTest, WorksWithoutTheComposeSequencesOfTheUser) {
    look_at_the_desktop();
    without_answers([&](const std::string &drive) {
        lock({.environment = {{"XCOMPOSEFILE", drive + "/XCompose"}, {"LC_ALL", "en_US.UTF-8"}}});
        // It hangs with the first key, and so does the next one.
        for (int i = 0; i < 2; ++i) {
            until([&] { return shows_lock("HEADLESS-1") && shows_lock("HEADLESS-2"); });
            const auto before = program->screens();
            until([&] {
                desktop->type("x"); // More than once, in case it has no keyboard yet.
                expect_hidden();
                return !std::ranges::includes(before, program->screens()); // a new one
            });
        }
        until([&] { return shows_lock("HEADLESS-1") && shows_lock("HEADLESS-2"); });
        pass(500ms);
        desktop->tap(KEY_ESC);
        enter("secret");
        until([&] { return program->ended().has_value(); });
        EXPECT_EQ(program->ended(), 0) << program->log();
        EXPECT_FALSE(find_lock()) << "those that hang must not keep it announced";
    });
}

// Libwayland can write down every key, and so the password.
TEST_P(LockTest, WritesNoKeysIntoItsMessages) {
    configure("print('hello') ui.lock_screen { content = function() return ui.entry {} end }");
    lock({.environment = {{"WAYLAND_DEBUG", "1"}}});
    enter("secret");
    expect_unlocked();
    EXPECT_TRUE(program->log().contains("hello"));
    EXPECT_FALSE(program->log().contains("wl_keyboard"));
}

// Also one with the number of the usual output.
TEST_P(LockTest, TellsAnyDescriptorThatItIsLocked) {
    configure("print('hello') ui.lock_screen { content = function() return ui.entry {} end }");
    for (const int number : {1, 2}) {
        for (const bool background : {false, true}) {
            SCOPED_TRACE(std::to_string(number) + (background ? " in the background" : ""));
            std::vector<std::string> options;
            if (background) {
                options.emplace_back("--background");
            }
            start({.options = options, .ready = number});
            until([&] { return program->let_go(); });
            EXPECT_EQ(program->told(), "\n") << "and nothing else";
            expect_hidden();
            if (!background) {
                const auto before = program->screens();
                ASSERT_EQ(before.size(), 1U);
                kill(*before.begin(), SIGKILL);
                until([&] { return shows_lock("HEADLESS-1") && shows_lock("HEADLESS-2"); });
            }
            until([&] { return program->ended().has_value() == background; });
            enter("secret");
            until([&] { return shows(green, "HEADLESS-1") && shows(green, "HEADLESS-2"); });
            until([&] { return program->ended().has_value(); });
            EXPECT_EQ(program->ended(), 0);
        }
    }
}

INSTANTIATE_TEST_SUITE_P(Compositors, LockTest, ::testing::Values("sway", "labwc"),
                         [](const auto &item) { return std::string(item.param); });

} // namespace
} // namespace minnow::lock
