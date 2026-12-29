#include "base/picture.hpp"
#include "files.hpp"
#include "image/cache.hpp"
#include "image/known.hpp"
#include "image/protocol.hpp"
#include "slow_drive.hpp"
#include "support/drives.hpp"
#include "support/mounting.hpp"

#include <algorithm>
#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <functional>
#include <gtest/gtest.h>
#include <map>
#include <optional>
#include <string>
#include <sys/ptrace.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <sys/uio.h>
#include <sys/wait.h>
#include <unistd.h>
#include <vector>

namespace minnow::image {
namespace {

using namespace std::chrono_literals;

class CacheTest : public ::testing::Test {
  protected:
    CacheTest() {
        setenv("HOME", files.path().c_str(), 1);
        setenv("XDG_CACHE_HOME", (files.path() + "/cache").c_str(), 1);
        setenv("XDG_DATA_HOME", (files.path() + "/data").c_str(), 1);
        setenv("XDG_DATA_DIRS", (files.path() + "/usr").c_str(), 1);
        // Counts how often it is started.
        script("exec \"" MINNOW_IMAGE "\"");
    }

    void script(const std::string &commands) {
        options.helper = files.write("helper.sh", "#!/bin/sh\necho start >> \"" + files.path() +
                                                      "/starts\"\n" + commands + "\n");
        ASSERT_EQ(chmod(options.helper.c_str(), 0700), 0);
    }
    int starts() const {
        std::ifstream log(files.path() + "/starts");
        int count = 0;
        for (std::string line; std::getline(log, line);) {
            ++count;
        }
        return count;
    }

    Cache &cache() {
        if (!cache_) {
            cache_.emplace(*loop, options);
        }
        return *cache_;
    }
    Handle request(const Request &request) {
        return cache().request(request, [this] { ++changes; });
    }
    Handle request(const std::string &source, int size = 24) {
        return request({.source = source, .width = size});
    }

    // Runs the loop until the condition holds.
    void until(const std::function<bool()> &condition) {
        const auto deadline = Loop::Clock::now() + 60s;
        while (!condition()) {
            ASSERT_LT(Loop::Clock::now(), deadline);
            loop->turn(20ms);
        }
    }
    void until_loaded(const Handle &handle) {
        until([&] { return handle.state() != State::loading; });
    }
    void until_helper_gone() {
        until([this] { return !cache().usage().helper_running; });
    }
    static std::uint32_t middle(const Handle &handle) {
        const auto *picture = handle.picture();
        return picture == nullptr
                   ? 0
                   : picture->pixels[picture->height / 2 * picture->stride + picture->width / 2];
    }

    // A theme with one folder, for icons of 24 pixels.
    void theme(const std::string &name, const std::string &parents = "") {
        files.write("usr/icons/" + name + "/index.theme",
                    "[Icon Theme]\nInherits=" + parents +
                        "\nDirectories=s\n[s]\nSize=24\nType=Fixed\n");
    }

    TemporaryFolder files;
    CacheOptions options;
    std::unique_ptr<Loop> loop = std::move(*Loop::create());
    int changes = 0;

  private:
    std::optional<Cache> cache_;
};

TEST_F(CacheTest, LoadsAFile) {
    const auto handle = request(files.write("red.png", make_png(48, 48, 0xffff0000)));
    EXPECT_EQ(handle.state(), State::loading);
    EXPECT_EQ(handle.picture(), nullptr);
    EXPECT_EQ(changes, 0) << "never from inside of request()";
    until_loaded(handle);
    ASSERT_EQ(handle.state(), State::ready) << handle.error();
    EXPECT_EQ(changes, 1);
    EXPECT_EQ(handle.picture()->width, 24);
    EXPECT_EQ(handle.natural_width(), 48);
    EXPECT_EQ(middle(handle), 0xffff0000U);
    EXPECT_EQ(cache().usage().bytes, 24U * 24 * 4);
}

TEST_F(CacheTest, LoadsAddresses) {
    files.write("a b%c.png", make_png(8, 8, 0xffff0000));
    const auto good = request("file://" + files.path() + "/a%20b%25c.png");
    const auto host = request("file://localhost" + files.path() + "/a%20b%25c.png");
    const auto odd = request("file://" + files.path() + "/a b%c.png");
    until([&] {
        return good.state() != State::loading && host.state() != State::loading &&
               odd.state() != State::loading;
    });
    EXPECT_EQ(good.state(), State::ready);
    EXPECT_EQ(host.state(), State::ready);
    EXPECT_EQ(odd.state(), State::ready);
    for (const auto *nonsense : {"file://", "file://x", "", "a/b", "../a", "%", "file:///%", "/"}) {
        const auto handle = request(nonsense);
        until_loaded(handle);
        EXPECT_NE(handle.state(), State::ready) << nonsense;
    }
    EXPECT_EQ(request(std::string("/a\0b", 4)).state(), State::missing);
    EXPECT_EQ(request(std::string(1 << 20, 'x')).state(), State::missing);
    EXPECT_EQ(request("/" + std::string(1 << 20, 'x')).state(), State::missing);
}

TEST_F(CacheTest, EverybodySharesTheSamePixelsAndOneStart) {
    const auto file = files.write("red.svg", make_svg("red"));
    const auto first = request(file);
    const auto second = request(file);
    const auto larger = request(file, 48);
    until([&] { return changes == 3; });
    const auto third = request(file);
    EXPECT_EQ(third.state(), State::ready) << "at once";
    EXPECT_EQ(first.picture(), second.picture());
    EXPECT_EQ(first.picture(), third.picture());
    EXPECT_NE(first.picture()->id, larger.picture()->id);
    EXPECT_EQ(cache().usage().pictures, 2U);
    until_helper_gone();
    EXPECT_EQ(changes, 3);
    EXPECT_EQ(starts(), 1);
}

TEST_F(CacheTest, NoProcessStaysBehind) {
    const auto handle = request(files.write("red.svg", make_svg("red")));
    until_loaded(handle);
    until_helper_gone();
    EXPECT_EQ(waitpid(-1, nullptr, WNOHANG), -1);
    EXPECT_EQ(errno, ECHILD);
    // It starts again when needed.
    const auto next = request(files.write("blue.svg", make_svg("blue")));
    until_loaded(next);
    EXPECT_EQ(next.state(), State::ready);
    EXPECT_EQ(starts(), 2);
}

TEST_F(CacheTest, LoadsMoreThanFitsIntoTheSocket) {
    std::vector<Handle> handles;
    for (int i = 0; i < 1000; ++i) {
        handles.push_back(
            request(files.write("many/" + std::to_string(i) + ".png",
                                make_png(1, 1, 0xff000000U + static_cast<unsigned>(i)))));
    }
    until([&] { return changes == 1000; });
    for (int i = 0; i < 1000; ++i) {
        ASSERT_EQ(middle(handles[static_cast<std::size_t>(i)]),
                  0xff000000U + static_cast<unsigned>(i));
    }
    EXPECT_EQ(starts(), 1);
}

TEST_F(CacheTest, WaitsWhileTheSocketIsFull) {
    // 64 requests with a path this long are more than the kernel buffers.
    std::string path = "deep/";
    while (files.path().size() + path.size() < 3700) {
        path += std::string(200, 'x') + "/";
    }
    const auto file = files.write(path + "red.png", make_png(8, 8, 0xffff0000));
    std::vector<Handle> handles;
    for (int i = 1; i <= 100; ++i) {
        handles.push_back(request(file, i));
    }
    until([&] { return changes == 100; });
    EXPECT_TRUE(std::ranges::all_of(
        handles, [](const auto &handle) { return handle.state() == State::ready; }));
    EXPECT_EQ(starts(), 1);
}

TEST_F(CacheTest, NothingStartsForRequestsThatWereGivenUp) {
    {
        const auto handle = request(files.write("red.png", make_png(8, 8, 0xffff0000)));
    }
    EXPECT_EQ(cache().usage().pictures, 0U);
    for (int i = 0; i < 5; ++i) {
        loop->turn(1ms);
    }
    EXPECT_EQ(starts(), 0);
    EXPECT_EQ(changes, 0);
}

TEST_F(CacheTest, UnusedPicturesStayForAWhile) {
    options.unused = 300ms;
    const auto file = files.write("red.png", make_png(8, 8, 0xffff0000));
    const auto used = request(file, 48);
    std::optional<Handle> handle = request(file);
    until([&] { return changes == 2; });
    const auto dropped = Loop::Clock::now();
    handle.reset();
    EXPECT_EQ(cache().usage().unused, 1U);
    until([&] { return cache().usage().unused == 0; });
    EXPECT_GE(Loop::Clock::now() - dropped, 300ms);
    EXPECT_EQ(used.state(), State::ready);
    EXPECT_EQ(cache().usage().bytes, 48U * 48 * 4);
}

TEST_F(CacheTest, ShrinkKeepsWhatIsInUse) {
    const auto file = files.write("red.png", make_png(8, 8, 0xffff0000));
    const auto used = request(file, 48);
    {
        const auto unused = request(file);
        until_loaded(unused);
    }
    until_loaded(used);
    EXPECT_EQ(cache().usage().pictures, 2U);
    cache().shrink();
    EXPECT_EQ(cache().usage().pictures, 1U);
    EXPECT_EQ(cache().usage().bytes, 48U * 48 * 4);
    EXPECT_EQ(middle(used), 0xffff0000U);
}

TEST_F(CacheTest, TheLongestUnusedGoFirst) {
    options.bytes = 3 * 24 * 24 * 4;
    std::vector<std::string> file;
    for (unsigned i = 0; i <= 4; ++i) {
        file.push_back(files.write(std::to_string(i) + ".png", make_png(24, 24, 0xff000000U + i)));
    }
    const auto used = request(file[0]);
    until_loaded(used);
    for (unsigned i = 1; i <= 4; ++i) {
        until_loaded(request(file[i]));
    }
    EXPECT_EQ(cache().usage().pictures, 3U);
    EXPECT_EQ(cache().usage().bytes, options.bytes);
    EXPECT_EQ(middle(used), 0xff000000U);
    EXPECT_EQ(request(file[4]).state(), State::ready);
    EXPECT_EQ(request(file[3]).state(), State::ready);
    EXPECT_EQ(request(file[1]).state(), State::loading);
}

TEST_F(CacheTest, PicturesInUseHaveALimitToo) {
    options.total_bytes = 2 * 24 * 24 * 4;
    const auto file = files.write("red.svg", make_svg("red"));
    const auto one = request({.source = file, .width = 24, .height = 24, .fit = Fit::contain});
    until_loaded(one);
    const auto two = request(file);
    until_loaded(two);
    const auto three = request(file, 23);
    until_loaded(three);
    EXPECT_EQ(one.state(), State::ready);
    EXPECT_EQ(two.state(), State::ready);
    EXPECT_EQ(three.state(), State::failed);
    EXPECT_EQ(cache().usage().bytes, options.total_bytes);
}

TEST_F(CacheTest, FindsIconsByName) {
    theme("hicolor");
    theme("fancy", "hicolor");
    files.write("usr/icons/hicolor/s/app.svg", make_svg("red"));
    files.write("usr/icons/fancy/s/app.svg", make_svg("blue"));
    files.write("usr/icons/hicolor/s/other-symbolic.svg", make_svg("black"));
    const auto app = request("app");
    const auto symbolic = request("other-symbolic");
    until([&] { return changes == 2; });
    EXPECT_EQ(middle(app), 0xffff0000U);
    EXPECT_FALSE(app.symbolic());
    EXPECT_TRUE(symbolic.symbolic());

    // The old picture stays until the new one is there.
    cache().set_icon_theme("fancy");
    EXPECT_EQ(app.state(), State::loading);
    EXPECT_EQ(middle(app), 0xffff0000U);
    until([&] { return changes == 4; });
    EXPECT_EQ(middle(app), 0xff0000ffU);
    EXPECT_EQ(symbolic.state(), State::ready);
    cache().set_icon_theme("fancy");
    EXPECT_EQ(app.state(), State::ready) << "it is the same theme";
}

TEST_F(CacheTest, MissingIconsAreRemembered) {
    options.missing = 1h;
    options.linger = 1ms;
    theme("hicolor");
    const auto handle = request("app");
    until_loaded(handle);
    EXPECT_EQ(handle.state(), State::missing);
    EXPECT_EQ(request("app").state(), State::missing);
    until_helper_gone();
    EXPECT_EQ(starts(), 1);
    // Then the program is installed.
    files.write("usr/icons/hicolor/s/app.svg", make_svg("red"));
    EXPECT_EQ(request("app").state(), State::missing);
    cache().refresh();
    until_loaded(handle);
    EXPECT_EQ(middle(handle), 0xffff0000U);
    EXPECT_EQ(changes, 2);
    // And removed again.
    std::filesystem::remove(files.path() + "/usr/icons/hicolor/s/app.svg");
    cache().refresh();
    until_loaded(handle);
    EXPECT_EQ(handle.state(), State::missing);
    EXPECT_EQ(handle.picture(), nullptr);
    EXPECT_EQ(cache().usage().bytes, 0U);
}

TEST_F(CacheTest, MissingIconsAreLookedUpAgainLater) {
    options.missing = 0s;
    theme("hicolor");
    const auto handle = request("app");
    until_loaded(handle);
    EXPECT_EQ(handle.state(), State::missing);
    files.write("usr/icons/hicolor/s/app.svg", make_svg("red"));
    const auto again = request("app");
    until_loaded(again);
    EXPECT_EQ(again.state(), State::ready);
    EXPECT_EQ(handle.picture(), again.picture());
}

TEST_F(CacheTest, NoticesChangedFiles) {
    const auto old = request(files.write("a.png", make_png(8, 8, 0xffff0000)));
    until_loaded(old);
    files.write("a.png", make_png(9, 9, 0xff0000ff));
    const auto fresh = request(files.path() + "/a.png");
    until_loaded(fresh);
    EXPECT_EQ(middle(fresh), 0xff0000ffU);
    EXPECT_EQ(middle(old), 0xffff0000U);
}

TEST_F(CacheTest, NoticesChangedFilesWhileOthersMountSomething) {
    std::filesystem::create_directory(files.path() + "/mounted");
    const testing::Mounting mounting(files.path() + "/mounted");
    const auto file = files.write("a.png", make_png(8, 8, 0xffff0000));
    const auto end = Loop::Clock::now() + 20s;
    for (int disturbed = 0; mounting.running() && disturbed < 200 && Loop::Clock::now() < end;) {
        disturbed += testing::Mounting::disturbs(file.c_str()) ? 1 : 0;
        ASSERT_EQ(look_up(file).state, Known::State::file) << disturbed;
    }
    if (!mounting.running()) {
        GTEST_SKIP() << "This needs user namespaces";
    }
}

TEST_F(CacheTest, FilesTheKernelIsUnsureAboutAreCheckedOutside) {
    // The kernel does not follow such a path without some work, as if it had to
    // ask a network drive.
    const auto file = "/proc/self/root" + files.write("a.png", make_png(8, 8, 0xffff0000));
    const auto first = request(file);
    EXPECT_EQ(first.state(), State::loading);
    until_loaded(first);
    ASSERT_EQ(first.state(), State::ready) << first.error();
    const auto again = request(file);
    EXPECT_EQ(again.picture(), first.picture()) << "there is one, so it is shown at once";

    files.write("a.png", make_png(9, 9, 0xff0000ff));
    bool always_shown = true;
    until([&] {
        const auto later = request(file);
        always_shown = always_shown && later.picture() != nullptr;
        return middle(later) == 0xff0000ffU;
    });
    EXPECT_TRUE(always_shown);
    ASSERT_EQ(std::remove((files.path() + "/a.png").c_str()), 0);
    until([&] { return request(file).state() == State::missing; });
    files.write("a.png", make_png(8, 8, 0xff00ff00));
    until([&] { return middle(request(file)) == 0xff00ff00U; });
}

TEST_F(CacheTest, AFileThatMayNoLongerBeReadIsAnError) {
    const auto file = files.write("a.png", make_png(8, 8, 0xffff0000));
    const auto shown = request("/proc/self/root" + file);
    until_loaded(shown);
    ASSERT_EQ(shown.state(), State::ready) << shown.error();
    files.write("a.png", make_png(9, 9, 0xff0000ff));
    ASSERT_EQ(chmod(file.c_str(), 0), 0);
    until([&] { return request("/proc/self/root" + file).state() == State::failed; });
}

TEST_F(CacheTest, APictureStaysIfOnlyTheRightToReadItGoes) {
    const auto file = "/proc/self/root" + files.write("a.png", make_png(8, 8, 0xffff0000));
    const auto shown = request(file);
    until_loaded(shown);
    ASSERT_EQ(shown.state(), State::ready) << shown.error();
    until_helper_gone();
    ASSERT_EQ(chmod(file.c_str(), 0), 0);
    until([&] {
        static_cast<void>(request(file));
        return starts() == 2;
    });
    until_helper_gone();
    EXPECT_EQ(middle(shown), 0xffff0000U) << shown.error();
    EXPECT_EQ(changes, 1);
}

TEST_F(CacheTest, FilesTheKernelIsUnsureAboutAreNotDecodedAgain) {
    const auto good = "/proc/self/root" + files.write("a.png", make_png(8, 8, 0xffff0000));
    const auto bad = "/proc/self/root" + files.write("b.png", "nonsense");
    const auto first = request(good);
    const auto second = request(bad);
    until([&] { return changes == 2; });
    const auto id = first.picture()->id;
    for (int round = 1; round <= 2; ++round) {
        const auto start = Loop::Clock::now();
        until([&] { return Loop::Clock::now() - start >= 1050ms; });
        until_helper_gone();
        const auto again = request(good);
        const auto still_bad = request(bad);
        EXPECT_EQ(again.state(), State::ready);
        EXPECT_EQ(still_bad.state(), State::failed);
        until([&] { return starts() == round + 1; });
        until_helper_gone();
        EXPECT_EQ(changes, 2);
        EXPECT_EQ(first.picture()->id, id);
    }
}

// Keeps librsvg busy for hours.
std::string endless_svg() {
    std::string content = "<filter id='a'>";
    for (int i = 0; i < 3000; ++i) {
        content += "<feTurbulence numOctaves='9'/>";
    }
    content += "</filter>";
    for (int i = 0; i < 2000; ++i) {
        content += "<rect width='9' height='9' filter='url(#a)'/>";
    }
    return make_svg(content, "viewBox='0 0 9 9'");
}

TEST_F(CacheTest, ADeadDriveHoldsUpNothingElse) {
    theme("hicolor");
    files.write("usr/icons/hicolor/s/mail.png", make_png(24, 24, 0xffff0000));
    testing::with_drives(files.path(), [&](testing::Drives &drives) {
        const auto &dead = drives.dead;
        const auto app = Picture::create({.icon = "chat", .folder = dead + "/icons"});
        std::vector<Handle> stuck;
        for (int i = 0; i < 10; ++i) {
            stuck.push_back(request(dead + "/cover" + std::to_string(i) + ".png"));
        }
        stuck.push_back(request(app->name()));
        std::vector<Handle> good;
        good.push_back(request("mail"));
        for (int i = 0; i < 10; ++i) {
            good.push_back(
                request(files.write(std::to_string(i) + ".png", make_png(8, 8, 0xffff0000))));
            good.push_back(request(files.write(std::to_string(i) + ".svg", make_svg("red"))));
        }
        for (const auto &handle : good) {
            until_loaded(handle);
            EXPECT_EQ(middle(handle), 0xffff0000U) << handle.error();
        }
        for (const auto &handle : stuck) {
            EXPECT_EQ(handle.state(), State::loading);
        }
        // Once the drive is known to be gone, its pictures fail.
        drives.connection.reset();
        for (const auto &handle : stuck) {
            until_loaded(handle);
            EXPECT_NE(handle.state(), State::ready);
        }
        EXPECT_EQ(starts(), 1);
    });
}

TEST_F(CacheTest, NothingNeedsACacheOnADeadDrive) {
    const auto dead = files.path() + "/dead";
    setenv("XDG_CACHE_HOME", dead.c_str(), 1);
    testing::with_drives(files.path(), [&](testing::Drives &drives) {
        auto &connection = drives.connection;
        {
            const SlowDrive drive(connection.get(), {}, SlowDrive::Mode::dead);
            const auto red = request(files.write("red.svg", make_svg("red")));
            until_loaded(red);
            EXPECT_EQ(middle(red), 0xffff0000U) << red.error();
            until_helper_gone();
            EXPECT_EQ(starts(), 1);
        }
        connection.reset();
    });
}

TEST_F(CacheTest, IconThemesOnADeadDriveHoldUpNoFiles) {
    const auto dead = files.path() + "/dead";
    setenv("XDG_DATA_DIRS", (files.path() + "/usr:" + dead).c_str(), 1);
    theme("hicolor");
    files.write("usr/icons/hicolor/s/mail.png", make_png(24, 24, 0xffff0000));
    testing::with_drives(files.path(), [&](testing::Drives &drives) {
        auto &connection = drives.connection;
        {
            SlowDrive drive(connection.get(), {}, SlowDrive::Mode::dead);
            std::vector<Handle> icons;
            for (int i = 0; i < 20; ++i) {
                icons.push_back(request("mail", 16 + i));
            }
            const auto red = request(files.write("red.png", make_png(8, 8, 0xffff0000)));
            until_loaded(red);
            EXPECT_EQ(middle(red), 0xffff0000U) << red.error();
            for (const auto &handle : icons) {
                EXPECT_EQ(handle.state(), State::loading);
            }
            drive.answer_all();
            for (const auto &handle : icons) {
                until_loaded(handle);
                EXPECT_EQ(middle(handle), 0xffff0000U) << handle.error();
            }
            EXPECT_EQ(starts(), 1);
        }
        connection.reset();
        until_helper_gone();
    });
}

// The kernel knows the folder there, so only the search itself has to wait.
TEST_F(CacheTest, SearchingADeadDriveDoesNotCountForAnother) {
    const auto dead = files.path() + "/dead";
    // Pictures from the drive of the last folder have to get through.
    setenv("XDG_DATA_DIRS", (files.path() + "/far:/usr/share:" + files.path() + "/usr").c_str(), 1);
    std::filesystem::create_directories(files.path() + "/far");
    std::filesystem::create_symlink(dead, files.path() + "/far/icons");
    testing::with_drives(files.path(), [&](testing::Drives &drives) {
        auto &connection = drives.connection;
        {
            SlowDrive drive(connection.get(), {}, SlowDrive::Mode::dead);
            std::vector<Handle> icons;
            for (int i = 0; i < 20; ++i) {
                icons.push_back(request("minnow-test", 16 + i));
            }
            const auto red = request(files.write("red.png", make_png(8, 8, 0xffff0000)));
            until_loaded(red);
            EXPECT_EQ(middle(red), 0xffff0000U) << red.error();
            for (const auto &handle : icons) {
                EXPECT_EQ(handle.state(), State::loading);
            }
            drive.answer_all();
        }
        connection.reset();
        until_helper_gone();
    });
}

// The folders in /proc of the helpers, those that have ended included.
std::vector<std::filesystem::path> processes() {
    std::vector<std::filesystem::path> result;
    std::error_code gone;
    for (const auto &entry : std::filesystem::directory_iterator("/proc", gone)) {
        std::string name;
        std::getline(std::ifstream(entry.path() / "comm"), name);
        // Other tests may run at the same time, but not in this namespace.
        std::error_code hidden;
        if (name == "minnow-image" &&
            std::filesystem::equivalent(entry.path() / "ns/user", "/proc/self/ns/user", hidden)) {
            result.push_back(entry.path());
        }
    }
    return result;
}

TEST_F(CacheTest, ManyPicturesOnADeadDriveDoNotHoldUpOthers) {
    testing::with_drives(files.path(), [&](testing::Drives &drives) {
        const auto &folder = drives.dead;
        {
            const SlowDrive drive(drives.connection.get(), {}, SlowDrive::Mode::dead);
            std::vector<Handle> covers;
            for (int i = 0; i < 200; ++i) {
                // They need not lie in the same folder, and links may lead there.
                std::filesystem::create_symlink(folder + "/" + std::to_string(i),
                                                files.path() + "/link" + std::to_string(i));
                covers.push_back(request(folder + "/" + std::to_string(i) + "/cover.png"));
                covers.push_back(request(files.path() + "/link" + std::to_string(i)));
            }
            const auto good = request(files.write("good.png", make_png(8, 8, 0xffff0000)));
            until_loaded(good);
            EXPECT_EQ(middle(good), 0xffff0000U) << good.error();
            const auto loading = [&] {
                return std::ranges::count_if(
                    covers, [](const Handle &handle) { return handle.state() == State::loading; });
            };
            EXPECT_EQ(loading(), 400) << "it had to wait for them";
            EXPECT_LE(processes().size(), 12U);
            // And they do not take turns in failing.
            const auto start = Loop::Clock::now();
            until([&] { return loading() == 0; });
            EXPECT_LT(Loop::Clock::now() - start, 25s);
            EXPECT_EQ(starts(), 1);
        }
        drives.connection.reset();
        until_helper_gone();
        EXPECT_EQ(processes().size(), 0U);
    });
}

TEST_F(CacheTest, PicturesStayWhenTheirDriveGoes) {
    testing::with_drives(files.path(), [&](testing::Drives &drives) {
        const auto &folder = drives.dead;
        std::optional<SlowDrive> drive(
            std::in_place, drives.connection.get(),
            std::map<std::string, std::string>{{"a.png", make_png(8, 8, 0xffff0000)}},
            SlowDrive::Mode::answer);
        const auto shown = request(folder + "/a.png");
        until_loaded(shown);
        ASSERT_EQ(shown.state(), State::ready) << shown.error();
        until_helper_gone();
        drive.reset();
        drives.connection.reset();
        const auto start = Loop::Clock::now();
        until([&] { return Loop::Clock::now() - start >= 1050ms; });
        const auto again = request(folder + "/a.png");
        until([&] { return starts() == 2; });
        until_helper_gone();
        EXPECT_EQ(again.state(), State::ready);
        EXPECT_EQ(middle(shown), 0xffff0000U);
        EXPECT_EQ(changes, 1);
    });
}

TEST_F(CacheTest, ANewVersionThatTakesTooLongReplacesTheOldOneOnASlowDrive) {
    const auto folder = files.path() + "/dead";
    testing::with_drives(files.path(), [&](testing::Drives &drives) {
        auto &connection = drives.connection;
        {
            SlowDrive drive(connection.get(), {{"a.png", make_png(8, 8, 0xffff0000)}},
                            SlowDrive::Mode::keep_second_look);
            const auto shown = request(folder + "/a.png");
            until_loaded(shown);
            ASSERT_EQ(shown.state(), State::ready) << shown.error();
            // So large that it is only read again once it may be drawn.
            auto content = make_png(8, 8, 0xff0000ff);
            content.resize(std::size_t{300} << 10);
            drive.replace("a.png", content);
            until([&] { return request(folder + "/a.png").state() == State::failed; });
            drive.answer_all();
        }
        connection.reset();
        until_helper_gone();
    });
}

TEST_F(CacheTest, AFailedPictureGetsAnotherChanceWhenItsDriveIsBack) {
    options.missing = 1500ms;
    testing::with_drives(files.path(), [&](testing::Drives &drives) {
        const auto &folder = drives.dead;
        const auto good = make_png(8, 8, 0xffff0000);
        {
            // It delivers nonsense at first, for a file that never looks different.
            SlowDrive drive(drives.connection.get(), {{"a.png", std::string(good.size(), 'x')}},
                            SlowDrive::Mode::answer);
            const auto shown = request(folder + "/a.png");
            until_loaded(shown);
            EXPECT_EQ(shown.state(), State::failed);
            drive.replace("a.png", good);
            // Asking for it all the time does not put that off.
            until([&] {
                static_cast<void>(request(folder + "/a.png"));
                return shown.state() == State::ready;
            });
            EXPECT_EQ(middle(shown), 0xffff0000U);
        }
        drives.connection.reset();
        until_helper_gone();
    });
}

TEST_F(CacheTest, StuckProcessesDoNotAddUp) {
    options.linger = 1ms;
    options.missing = 0s;
    testing::with_drives(files.path(), [&](testing::Drives &drives) {
        const auto &folder = drives.dead;
        {
            SlowDrive drive(drives.connection.get(), {}, SlowDrive::Mode::dead);
            // Each round has as many as may wait for one drive.
            for (int round = 0; round < 2; ++round) {
                std::vector<Handle> covers;
                for (int i = 0; i < 8; ++i) {
                    covers.push_back(request(folder + "/" + std::to_string(i) + ".png"));
                }
                for (const auto &handle : covers) {
                    until_loaded(handle);
                    EXPECT_EQ(handle.state(), State::failed);
                }
                const auto good = request(
                    files.write(std::to_string(round) + ".png", make_png(8, 8, 0xffff0000)));
                until_loaded(good);
                EXPECT_EQ(middle(good), 0xffff0000U) << good.error();
                for (int i = 0; i < 20; ++i) {
                    loop->turn(5ms);
                }
                EXPECT_LE(processes().size(), 12U);
                EXPECT_EQ(starts(), 1);
            }
            EXPECT_GE(processes().size(), 8U) << "or there is nothing to test";
            // Once the drive is back, all of them go.
            drive.answer_all();
            until_helper_gone();
        }
        drives.connection.reset();
        EXPECT_EQ(processes().size(), 0U);
    });
}

TEST_F(CacheTest, StuckHelpersDoNotAddUp) {
    options.linger = 1ms;
    options.patience = 100ms;
    testing::with_drives(files.path(), [&](testing::Drives &drives) {
        const auto &folder = drives.dead;
        script("exec cat \"" + folder + "/theme\"");
        {
            const SlowDrive drive(drives.connection.get(), {}, SlowDrive::Mode::dead);
            const auto red = files.write("red.png", make_png(8, 8, 0xffff0000));
            for (int size = 1; size <= 10; ++size) {
                const auto handle = request(red, size);
                until_loaded(handle);
                EXPECT_EQ(handle.state(), State::failed);
            }
            EXPECT_GE(starts(), 3) << "or there is nothing to test";
            // One that was only just stopped may not have ended yet.
            EXPECT_LE(starts(), 4);
        }
        drives.connection.reset();
        until_helper_gone();
    });
}

// For each process that decodes, how many parts of its memory others see.
std::vector<int> shared_parts() {
    std::vector<int> result;
    for (const auto &process : processes()) {
        std::ifstream status(process / "status");
        bool confined = false;
        for (std::string line; std::getline(status, line);) {
            confined = confined || line == "Seccomp:\t2";
        }
        std::ifstream maps(process / "maps");
        int lines = 0;
        int shared = 0;
        for (std::string line; std::getline(maps, line); ++lines) {
            shared += line.contains(" rw-s ") ? 1 : 0;
        }
        // It may have just ended.
        if (confined && lines > 0) {
            result.push_back(shared);
        }
    }
    return result;
}

TEST_F(CacheTest, DecodersOnlyReachTheirOwnResult) {
    // For the rights to look at them.
    testing::with_drives(files.path(), [&](testing::Drives &) {
        const auto file = files.write("endless.svg", endless_svg());
        std::vector<Handle> endless;
        for (int i = 0; i < 9; ++i) {
            endless.push_back(request(file, 16 + i));
        }
        std::vector<int> parts;
        until([&] {
            parts = shared_parts();
            return parts.size() == 3;
        });
        EXPECT_EQ(parts, std::vector<int>({1, 1, 1}));
    });
}

// Lets a process that is being traced run to its end, but then changes its result.
bool end_as_held(pid_t pid) {
    constexpr long held = 7;
    int status = 0;
    while (waitpid(pid, &status, __WALL) == pid && WIFSTOPPED(status)) {
        __ptrace_syscall_info call{};
        ptrace(PTRACE_GET_SYSCALL_INFO, pid, sizeof(call), &call);
        if (call.op != PTRACE_SYSCALL_INFO_ENTRY || call.entry.nr != SYS_exit_group) {
            ptrace(PTRACE_SYSCALL, pid, nullptr, nullptr);
            continue;
        }
        // The only memory it still shares is its result, which starts with how it ended.
        std::ifstream maps("/proc/" + std::to_string(pid) + "/maps");
        std::string line;
        while (std::getline(maps, line) && !line.contains(" rw-s ")) {
        }
        const bool changed = !line.empty() && ptrace(PTRACE_POKEDATA, pid,
                                                     std::stoull(line, nullptr, 16), held) == 0;
        return ptrace(PTRACE_DETACH, pid, nullptr, nullptr) == 0 && changed;
    }
    return false;
}

TEST_F(CacheTest, NobodyWaitsForADriveAfterDecodingOnASlowDrive) {
    const auto folder = files.path() + "/dead";
    testing::with_drives(files.path(), [&](testing::Drives &drives) {
        auto &connection = drives.connection;
        {
            SlowDrive drive(connection.get(), {{"a.png", make_png(8, 8, 0xffff0000)}},
                            SlowDrive::Mode::keep_content);
            const auto handle = request(folder + "/a.png");
            until([&] { return drive.files_waited_for() == 1; });
            // The helper is older than the process it has started.
            pid_t pid = 0;
            for (const auto &process : processes()) {
                pid = std::max(pid, std::atoi(process.filename().c_str()));
            }
            ASSERT_EQ(ptrace(PTRACE_SEIZE, pid, nullptr, PTRACE_O_TRACESYSGOOD), 0);
            ASSERT_EQ(ptrace(PTRACE_INTERRUPT, pid, nullptr, nullptr), 0);
            drive.answer_all();
            ASSERT_TRUE(end_as_held(pid));
            until_loaded(handle);
            EXPECT_EQ(handle.state(), State::failed);
            EXPECT_TRUE(handle.error().contains("nonsense")) << handle.error();
        }
        connection.reset();
        until_helper_gone();
    });
}

TEST_F(CacheTest, TheShellEndsSoonDespiteStuckHelpers) {
    options.linger = 1ms;
    options.patience = 100ms;
    const auto folder = files.path() + "/dead";
    script("exec cat \"" + folder + "/theme\"");
    testing::with_drives(files.path(), [&](testing::Drives &drives) {
        auto &connection = drives.connection;
        SlowDrive drive(connection.get(), {}, SlowDrive::Mode::dead);
        const auto red = files.write("red.png", make_png(8, 8, 0xffff0000));
        auto shell = std::make_unique<Cache>(*loop, options);
        for (int size = 1; starts() < 3; ++size) {
            const auto handle = shell->request({.source = red, .width = size}, {});
            until_loaded(handle);
        }
        // One second for all of them, not for each.
        const auto start = Loop::Clock::now();
        shell.reset();
        EXPECT_LT(Loop::Clock::now() - start, 2500ms);
        drive.answer_all();
    });
}

TEST_F(CacheTest, EveryPictureComesOnceASlowDriveAnswers) {
    testing::with_drives(files.path(), [&](testing::Drives &drives) {
        const auto &folder = drives.dead;
        std::map<std::string, std::string> pictures;
        for (int i = 0; i < 100; ++i) {
            pictures[std::to_string(i) + ".png"] = make_png(8, 8, 0xffff0000);
        }
        {
            SlowDrive drive(drives.connection.get(), pictures, SlowDrive::Mode::keep_content);
            std::vector<Handle> covers;
            for (const auto &[name, unused] : pictures) {
                covers.push_back(request(folder + "/" + name));
            }
            until([&] { return drive.files_waited_for() >= 8; });
            EXPECT_LE(processes().size(), 12U);
            drive.answer_all();
            for (const auto &handle : covers) {
                until_loaded(handle);
                EXPECT_EQ(middle(handle), 0xffff0000U) << handle.error();
            }
        }
        drives.connection.reset();
        until_helper_gone();
    });
}

TEST_F(CacheTest, PicturesOnADeadDriveFailInTheEnd) {
    testing::with_drives(files.path(), [&](testing::Drives &drives) {
        const auto cover = request(drives.dead + "/cover.png");
        until_loaded(cover);
        EXPECT_EQ(cover.state(), State::failed);
        EXPECT_NE(cover.error().find("too long to load"), std::string::npos) << cover.error();
        until_helper_gone();
    });
}

TEST_F(CacheTest, DrawnIconsComeFromTheDiskNextTime) {
    theme("hicolor");
    options.linger = 1ms;
    const auto icon = files.write("usr/icons/hicolor/s/app.svg", make_svg("red"));
    const auto load = [&] {
        cache().shrink();
        const auto handle = request("app");
        until_loaded(handle);
        until_helper_gone();
        return middle(handle);
    };
    EXPECT_EQ(load(), 0xffff0000U);
    const auto folder = files.path() + "/cache/minnow/images";
    ASSERT_FALSE(std::filesystem::is_empty(folder));
    // The stored picture is what counts now. Its last pixel is not the middle.
    const auto stored = std::filesystem::directory_iterator(folder)->path();
    const auto written = std::filesystem::last_write_time(stored);
    EXPECT_EQ(load(), 0xffff0000U);
    EXPECT_EQ(std::filesystem::last_write_time(stored), written) << "it was drawn again";
    // A new version of the icon is drawn again.
    files.write("usr/icons/hicolor/s/app.svg", make_svg("#0000ff"));
    EXPECT_EQ(load(), 0xff0000ffU);
}

TEST_F(CacheTest, DrawnIconsNeedNoProcessOfTheirOwn) {
    const auto drawn = files.write("drawn.svg", make_svg("red"));
    const auto fresh = files.write("fresh.svg", make_svg("red"));
    // Unlike /tmp, this is on a disk everywhere, and only disks can say what is
    // in memory.
    const TemporaryFolder disk("/var/tmp");
    setenv("XDG_CACHE_HOME", disk.path().c_str(), 1);
    const Fd file(open(disk.write("probe", "x").c_str(), O_RDONLY | O_CLOEXEC));
    char letter = 0;
    const iovec part{.iov_base = &letter, .iov_len = 1};
    if (geteuid() == 0 || preadv2(file.get(), &part, 1, 0, RWF_NOWAIT) != 1) {
        GTEST_SKIP() << "This needs a limit for processes, and files that can be read from memory";
    }
    options.linger = 1ms;
    until_loaded(request(drawn));
    until_helper_gone();
    cache().shrink();
    // A helper that cannot start any process.
    script("ulimit -u 1; exec \"" MINNOW_IMAGE "\"");
    const auto from_memory = request(drawn);
    const auto needs_process = request(fresh);
    until_loaded(from_memory);
    until_loaded(needs_process);
    EXPECT_EQ(middle(from_memory), 0xffff0000U) << from_memory.error();
    EXPECT_EQ(needs_process.state(), State::failed);
}

TEST_F(CacheTest, DrawnIconsAreKeptForEachColorOnlyIfItMatters) {
    options.linger = 1ms;
    const auto plain = files.write("plain.svg", make_svg("red"));
    const auto follows = files.write(
        "follows.svg", make_svg("<style>.ColorScheme-Text{color:#112233;}</style><rect width='9' "
                                "height='9' class='ColorScheme-Text' style='fill:currentColor'/>",
                                "viewBox='0 0 9 9'"));
    const auto kept = [&](const std::string &file, std::uint8_t red) {
        cache().shrink();
        const auto handle =
            request({.source = file, .width = 24, .color = paint::Color{.red = red}});
        until_loaded(handle);
        until_helper_gone();
        EXPECT_EQ(middle(handle), file == plain ? 0xffff0000U : 0xff000000U + (red << 16));
        const std::filesystem::directory_iterator all(files.path() + "/cache/minnow/images");
        return std::distance(begin(all), end(all));
    };
    EXPECT_EQ(kept(plain, 1), 1);
    EXPECT_EQ(kept(plain, 2), 1);
    EXPECT_EQ(kept(follows, 1), 2);
    EXPECT_EQ(kept(follows, 2), 3);
    EXPECT_EQ(kept(follows, 1), 3);
}

TEST_F(CacheTest, IconsWithAColorScheme) {
    const auto drawing = [](const std::string &name) {
        return make_svg("<style>." + name +
                            "{color:#112233;}</style><rect width='9' height='9' "
                            "class='" +
                            name + "' style='fill:currentColor'/>",
                        "viewBox='0 0 9 9'");
    };
    const auto follows = files.write("a.svg", drawing("ColorScheme-Text"));
    const auto ignores = files.write("b.svg", drawing("Other"));
    const paint::Color red{.red = 255};
    const paint::Color green{.green = 255};
    const auto with = [&](const std::string &file, std::optional<paint::Color> color) {
        auto handle = request({.source = file, .width = 24, .color = color});
        until_loaded(handle);
        return handle;
    };
    const auto plain = with(follows, {});
    EXPECT_EQ(middle(plain), 0xff112233U);
    EXPECT_EQ(middle(with(follows, red)), 0xffff0000U);
    EXPECT_EQ(middle(with(follows, green)), 0xff00ff00U);
    const auto any = with(ignores, red);
    EXPECT_EQ(middle(any), 0xff112233U);
    EXPECT_EQ(with(ignores, green).picture(), any.picture()) << "the color makes no difference";
    const auto symbolic = with(files.write("a-symbolic.svg", drawing("ColorScheme-Text")), red);
    EXPECT_EQ(middle(symbolic), 0xff112233U) << "the tint comes later";
    EXPECT_TRUE(symbolic.symbolic());
    EXPECT_EQ(with(files.path() + "/a-symbolic.svg", green).picture(), symbolic.picture());
}

TEST_F(CacheTest, BrokenAndEndlessFilesDoNotHoldUpOthers) {
    const auto endless = request(files.write("endless.svg", endless_svg()));
    const auto broken = request(files.write("broken.svg", "<svg"));
    std::vector<Handle> good;
    for (int i = 0; i < 20; ++i) {
        good.push_back(request(files.write(std::to_string(i) + ".svg", make_svg("red"))));
    }
    until([&] {
        return broken.state() == State::failed && std::ranges::all_of(good, [](const auto &handle) {
                   return handle.state() == State::ready;
               });
    });
    EXPECT_FALSE(broken.error().empty());
    EXPECT_EQ(endless.state(), State::loading);
    until_loaded(endless);
    EXPECT_EQ(endless.state(), State::failed);
    EXPECT_NE(endless.error().find("too long"), std::string::npos) << endless.error();
    until_helper_gone();
    EXPECT_EQ(starts(), 1);
}

#ifndef __SANITIZE_ADDRESS__
// The memory that belongs only to the helper and the processes it has started.
std::size_t helpers_memory() {
    std::map<pid_t, pid_t> parents;
    std::error_code gone;
    for (const auto &entry : std::filesystem::directory_iterator("/proc", gone)) {
        // "12 (name) S 11 ...", and the name may contain anything.
        std::string text;
        std::getline(std::ifstream(entry.path() / "stat"), text);
        if (const auto end = text.rfind(") "); end != std::string::npos) {
            parents[std::atoi(text.c_str())] = std::atoi(text.c_str() + end + 4);
        }
    }
    std::size_t pages = 0;
    for (const auto &[pid, parent] : parents) {
        if (parent == getpid() || (parents.contains(parent) && parents[parent] == getpid())) {
            std::ifstream file("/proc/" + std::to_string(pid) + "/statm");
            std::size_t total = 0;
            std::size_t used = 0;
            std::size_t shared = 0;
            file >> total >> used >> shared;
            pages += used - shared;
        }
    }
    return pages * static_cast<std::size_t>(sysconf(_SC_PAGESIZE));
}

// A few KiB on the disk, 4 bytes for each pixel in memory. It is wide, so with
// Fit::cover nearly all of it is cut off. Shrinking all of it without the
// compiler's optimization could take a slow computer longer than a decoder may.
std::string make_bomb(unsigned width, unsigned height) {
    png_image image{};
    image.version = PNG_IMAGE_VERSION;
    image.width = width;
    image.height = height;
    image.format = PNG_FORMAT_GRAY;
    const std::vector<std::uint8_t> black(std::size_t{width} * height);
    std::string bomb(std::size_t{1} << 20, '\0');
    png_alloc_size_t size = bomb.size();
    EXPECT_NE(png_image_write_to_memory(&image, bomb.data(), &size, 0, black.data(), 0, nullptr),
              0);
    bomb.resize(size);
    return bomb;
}

TEST_F(CacheTest, PicturesThatUnpackToALotTakeTurns) {
    const auto bomb = make_bomb(24000, 1500);
    std::vector<Handle> bombs;
    for (int i = 0; i < 5; ++i) {
        bombs.push_back(request({.source = files.write("bomb" + std::to_string(i) + ".png", bomb),
                                 .width = 24,
                                 .height = 24,
                                 .fit = Fit::cover}));
    }
    const auto red = request(files.write("red.png", make_png(8, 8, 0xffff0000)));
    const auto loading = [&] {
        return std::ranges::count_if(
            bombs, [](const Handle &handle) { return handle.state() == State::loading; });
    };
    std::size_t most = 0;
    const auto measured = [&](bool done) {
        most = std::max(most, helpers_memory());
        return done;
    };
    until([&] { return measured(red.state() != State::loading); });
    EXPECT_EQ(middle(red), 0xffff0000U);
    EXPECT_GE(loading(), 4) << "it had to wait for them";
    until([&] { return measured(loading() == 0); });
    EXPECT_GT(most, std::size_t{100} << 20) << "or there is nothing to test";
    EXPECT_LT(most, std::size_t{400} << 20);
    for (const auto &handle : bombs) {
        EXPECT_EQ(handle.state(), State::ready) << handle.error();
        EXPECT_EQ(middle(handle), 0xff000000U);
    }
}

// All files arrive in the same moment, after everybody has waited for a while.
// Returns the most memory the helpers had.
std::size_t memory_after_a_wait(Loop &loop, Cache &cache, const std::string &folder, Fd &connection,
                                const std::string &content, std::size_t count) {
    std::map<std::string, std::string> pictures;
    for (std::size_t i = 0; i < count; ++i) {
        pictures[std::to_string(i) + ".png"] = content;
    }
    std::size_t most = 0;
    {
        SlowDrive drive(connection.get(), pictures, SlowDrive::Mode::keep_content);
        std::vector<Handle> handles;
        for (const auto &[name, unused] : pictures) {
            handles.push_back(cache.request(
                {.source = folder + "/" + name, .width = 24, .height = 24, .fit = Fit::cover}, {}));
        }
        const auto deadline = Loop::Clock::now() + 9s;
        while (drive.files_waited_for() < count && Loop::Clock::now() < deadline) {
            loop.turn(20ms);
        }
        EXPECT_EQ(drive.files_waited_for(), count);
        drive.answer_all();
        while (std::ranges::any_of(
            handles, [](const Handle &handle) { return handle.state() == State::loading; })) {
            loop.turn(1ms);
            most = std::max(most, helpers_memory());
        }
        for (const auto &handle : handles) {
            EXPECT_EQ(handle.state(), State::ready) << handle.error();
        }
    }
    connection.reset();
    return most;
}

TEST_F(CacheTest, PicturesFromASlowDriveTakeTurnsToo) {
    testing::with_drives(files.path(), [&](testing::Drives &drives) {
        const auto &folder = drives.dead;
        const auto most = memory_after_a_wait(*loop, cache(), folder, drives.connection,
                                              make_bomb(19200, 1200), 8);
        EXPECT_GT(most, std::size_t{100} << 20) << "or there is nothing to test";
        EXPECT_LT(most, std::size_t{450} << 20);
        until_helper_gone();
    });
}

TEST_F(CacheTest, LargeFilesDoNotWaitForTheirTurnInMemory) {
    // Followed by 40 MiB that no decoder looks at.
    auto file = make_png(8, 8, 0xffff0000);
    file.resize(std::size_t{40} << 20);
    testing::with_drives(files.path(), [&](testing::Drives &drives) {
        const auto &folder = drives.dead;
        const auto most = memory_after_a_wait(*loop, cache(), folder, drives.connection, file, 8);
        EXPECT_LT(most, std::size_t{160} << 20);
        until_helper_gone();
    });
}
#endif

TEST_F(CacheTest, EndlessFilesTakeTurns) {
    std::vector<Handle> endless;
    for (int i = 0; i < 8; ++i) {
        endless.push_back(
            request(files.write("endless" + std::to_string(i) + ".svg", endless_svg())));
    }
    const auto red = request(files.write("red.png", make_png(8, 8, 0xffff0000)));
    until_loaded(red);
    EXPECT_EQ(middle(red), 0xffff0000U);
    EXPECT_GE(std::ranges::count_if(
                  endless, [](const Handle &handle) { return handle.state() == State::loading; }),
              5)
        << "it had to wait for them";
}

TEST_F(CacheTest, ManyFilesThatNeedTheFullShareDoNotHoldUpOthers) {
    // These take all turns, and then the first one keeps the full share for seconds.
    std::vector<Handle> endless;
    const auto drawing = files.write("endless.svg", endless_svg());
    for (int i = 0; i < 3; ++i) {
        endless.push_back(request(drawing, 16 + i));
    }
    // These fail at once, and wait for the full share to try again. They are more than
    // the helper gets at one time.
    std::vector<Handle> broken;
    const auto half = files.write("broken.png", make_png(8, 8, 0xffff0000).substr(0, 40));
    for (int i = 0; i < 90; ++i) {
        broken.push_back(request(half, 16 + i));
    }
    const auto red = request(files.write("red.png", make_png(8, 8, 0xffff0000)));
    until_loaded(red);
    EXPECT_EQ(middle(red), 0xffff0000U);
    EXPECT_GT(std::ranges::count_if(
                  broken, [](const Handle &handle) { return handle.state() == State::loading; }),
              64)
        << "it had to wait until some of them had failed";
}

TEST_F(CacheTest, OddFilesAreErrors) {
    const auto mode = [](const std::string &file) {
        struct stat info;
        return stat(file.c_str(), &info) == 0 ? info.st_mode : 0;
    };
    const auto pipe = files.path() + "/pipe.png";
    ASSERT_EQ(mkfifo(pipe.c_str(), 0600), 0);
    const auto closed = files.write("closed.png", make_png(8, 8, 0xffff0000));
    ASSERT_EQ(chmod(closed.c_str(), 0), 0);
    for (const auto &file : {pipe, closed, files.path(), files.write("empty.png", ""),
                             files.write("text.png", "hello"), std::string("/dev/zero"),
                             std::string("/proc/self/mem")}) {
        const auto handle = request(file);
        until_loaded(handle);
        EXPECT_EQ(handle.state(), State::failed) << file;
        EXPECT_NE(handle.error().find(file), std::string::npos) << handle.error();
        EXPECT_EQ(handle.error().ends_with("It is not a file"), !S_ISREG(mode(file)))
            << handle.error();
    }
    // The kernel may not know that yet, and the answer comes later then.
    const auto nothing = request("/does/not/exist.png");
    until_loaded(nothing);
    EXPECT_EQ(nothing.state(), State::missing);
}

TEST_F(CacheTest, WorksWithoutAHelper) {
    options.helper = files.path() + "/nothing";
    const auto handle = request(files.write("red.png", make_png(8, 8, 0xffff0000)));
    until_loaded(handle);
    EXPECT_EQ(handle.state(), State::failed);
    EXPECT_NE(handle.error().find("nothing"), std::string::npos) << handle.error();
    EXPECT_EQ(changes, 1);
}

TEST_F(CacheTest, AHelperThatMisbehavesIsAnError) {
    const auto red = files.write("red.png", make_png(8, 8, 0xffff0000));
    int size = 8;
    options.patience = 300ms;
    struct Case {
        const char *commands;
        const char *error;
    };
    for (const auto &[commands, error] :
         {Case{"exit 0", "unexpectedly"}, Case{"kill -9 $$", "unexpectedly"},
          Case{"echo nonsense >&0; exec sleep 1000", "unexpectedly"},
          Case{"exec sleep 1000", "too long"},
          // As long as an answer.
          Case{"printf %0200d 0 >&0; exec sleep 1000", "another version"}}) {
        SCOPED_TRACE(commands);
        script(commands);
        Cache bad(*loop, options);
        std::vector<Handle> handles;
        for (int i = 0; i < 100; ++i) {
            handles.push_back(bad.request({.source = red, .width = ++size}, {}));
        }
        until([&] {
            return std::ranges::all_of(
                handles, [](const auto &handle) { return handle.state() == State::failed; });
        });
        EXPECT_NE(handles[0].error().find(error), std::string::npos) << handles[0].error();
        until([&] { return !bad.usage().helper_running; });
    }
    EXPECT_EQ(waitpid(-1, nullptr, WNOHANG), -1);
}

TEST_F(CacheTest, APictureThatStopsTheHelperHarmsNoOther) {
    // The first helper has all of them when it ends. The second gets the first
    // picture alone and ends again.
    script("case $(wc -l < \"" + files.path() +
           "/starts\") in 1) count=3;; 2) count=1;; *) exec \"" MINNOW_IMAGE
           "\";; esac\nfor i in $(seq $count); do dd bs=64k count=1 2> /dev/null > /dev/null; "
           "done\nkill -9 $$");
    const auto bad = request(files.write("bad.png", make_png(8, 8, 0xffff0000)));
    const auto red = request(files.write("red.png", make_png(8, 8, 0xffff0000)));
    const auto blue = request(files.write("blue.png", make_png(8, 8, 0xff0000ff)));
    until_loaded(bad);
    until_loaded(red);
    until_loaded(blue);
    EXPECT_EQ(bad.state(), State::failed);
    EXPECT_EQ(middle(red), 0xffff0000);
    EXPECT_EQ(middle(blue), 0xff0000ff);
    EXPECT_EQ(starts(), 3);
}

TEST_F(CacheTest, AHelperThatHangsGetsASecondChance) {
    options.patience = 200ms;
    script("[ $(wc -l < \"" + files.path() +
           "/starts\") = 1 ] && exec sleep 1000\nexec \"" MINNOW_IMAGE "\"");
    // The second one may be too slow for this limit as well.
    const auto red = request(files.write("red.png", make_png(8, 8, 0xffff0000)));
    until([this] { return starts() == 2; });
    until_loaded(red);
}

TEST_F(CacheTest, StoppingTheShellStopsTheHelper) {
    script("exec sleep 1000");
    const auto red = files.write("red.png", make_png(8, 8, 0xffff0000));
    {
        Cache cache(*loop, options);
        const auto handle = cache.request({.source = red, .width = 8}, {});
        until([&] { return cache.usage().helper_running; });
    }
    EXPECT_EQ(waitpid(-1, nullptr, WNOHANG), -1);
}

TEST_F(CacheTest, CallbacksMayDoAnything) {
    const auto red = files.write("red.png", make_png(8, 8, 0xffff0000));
    const auto blue = files.write("blue.png", make_png(8, 8, 0xff0000ff));
    std::vector<Handle> handles;
    int runs = 0;
    for (int i = 0; i < 5; ++i) {
        handles.push_back(cache().request({.source = red, .width = 24}, [&] {
            ++runs;
            // This also ends the callbacks of all others.
            handles.clear();
            cache().shrink();
            cache().refresh();
            handles.push_back(request(blue));
        }));
    }
    until([&] { return changes == 1; });
    EXPECT_EQ(runs, 1);
    EXPECT_EQ(middle(handles[0]), 0xff0000ffU);
}

TEST_F(CacheTest, HandlesCanMove) {
    const auto red = files.write("red.png", make_png(8, 8, 0xffff0000));
    auto one = request(red);
    Handle two = std::move(one);
    until_loaded(two);
    EXPECT_EQ(changes, 1);
    two = {};
    EXPECT_FALSE(two);
    EXPECT_EQ(cache().usage().unused, 1U);
}

TEST_F(CacheTest, TakesPixelsFromOtherPrograms) {
    const std::vector<std::uint8_t> data(std::size_t{64} * 64 * 4, 0xff);
    {
        const auto good = cache().add({.data = data, .width = 64, .height = 64},
                                      {.width = 24, .height = 24, .fit = Fit::icon});
        EXPECT_EQ(good.state(), State::ready);
        EXPECT_EQ(good.picture()->width, 24);
        EXPECT_EQ(middle(good), 0xffffffffU);
        const auto bad = cache().add({.data = data, .width = 65, .height = 64}, {});
        EXPECT_EQ(bad.state(), State::failed);
        EXPECT_FALSE(bad.error().empty());
        EXPECT_EQ(cache().usage().bytes, 24U * 24 * 4);
    }
    EXPECT_EQ(cache().usage().pictures, 0U);
    EXPECT_EQ(cache().usage().bytes, 0U);
    EXPECT_EQ(starts(), 0);
}

// --- Pictures from other programs ---

std::shared_ptr<const minnow::Pixels> pixels_of(int width, int height, std::uint32_t color) {
    const auto size = static_cast<std::size_t>(width) * static_cast<std::size_t>(height);
    return std::make_shared<minnow::Pixels>(
        minnow::Pixels{.width = width, .height = height, .data = std::vector(size, color)});
}

std::vector<std::uint8_t> bytes_of(const std::string &file) {
    return {file.begin(), file.end()};
}

TEST_F(CacheTest, PixelsInMemoryAreReadyAtOnce) {
    auto picture = Picture::create({.pixels = pixels_of(64, 32, 0xff00ff00)});
    const auto name = picture->name();
    {
        const auto icon = request(name);
        ASSERT_EQ(icon.state(), State::ready) << icon.error();
        EXPECT_EQ(middle(icon), 0xff00ff00U);
        EXPECT_EQ(icon.picture()->width, 24);
        EXPECT_EQ(icon.picture()->height, 24);
        EXPECT_FALSE(icon.symbolic());
        // At its own size, for an element that goes by it.
        const auto whole = request({.source = name, .scale = 2, .fit = Fit::contain});
        ASSERT_EQ(whole.state(), State::ready) << whole.error();
        EXPECT_EQ(whole.natural_width(), 64);
        EXPECT_EQ(whole.natural_height(), 32);
        EXPECT_EQ(whole.picture()->width, 64);
        // Shared, whatever the color of the text is.
        const auto same = request({.source = name, .width = 24, .color = paint::Color{1, 2, 3}});
        EXPECT_EQ(same.picture(), icon.picture());
        // What is shown stays when the program is gone.
        picture.reset();
        EXPECT_EQ(middle(icon), 0xff00ff00U);
        cache().refresh();
        EXPECT_EQ(middle(icon), 0xff00ff00U);
    }
    // Nobody can ask for it again, so nothing is kept.
    EXPECT_EQ(cache().usage().pictures, 0U);
    EXPECT_EQ(cache().usage().bytes, 0U);
    EXPECT_EQ(request(name).state(), State::missing);
    EXPECT_EQ(changes, 0);
    EXPECT_EQ(starts(), 0);
}

TEST_F(CacheTest, FilesInMemoryAreDecodedOutside) {
    const auto png = Picture::create({.file = bytes_of(make_png(48, 48, 0xffff0000))});
    const auto svg = Picture::create({.file = bytes_of(make_svg("blue"))});
    const auto broken = Picture::create({.file = {1, 2, 3}});
    const auto first = request(png->name());
    const auto second = request(svg->name());
    const auto third = request(broken->name());
    EXPECT_EQ(first.state(), State::loading);
    until([&] { return changes == 3; });
    ASSERT_EQ(first.state(), State::ready) << first.error();
    EXPECT_EQ(middle(first), 0xffff0000U);
    EXPECT_EQ(first.natural_width(), 48);
    ASSERT_EQ(second.state(), State::ready) << second.error();
    EXPECT_EQ(middle(second), 0xff0000ffU);
    EXPECT_EQ(third.state(), State::failed);
    EXPECT_NE(third.error().find("a picture from another program"), std::string::npos)
        << third.error();
    until_helper_gone();
    // What other programs send is not kept on the disk.
    std::size_t kept = 0;
    std::error_code none;
    for (const auto &file : std::filesystem::recursive_directory_iterator(
             files.path() + "/cache", std::filesystem::directory_options::none, none)) {
        kept += file.is_regular_file() ? 1U : 0U;
    }
    EXPECT_EQ(kept, 0U);
}

TEST_F(CacheTest, PicturesInMemoryPreferTheIconTheme) {
    theme("hicolor");
    theme("Other", "hicolor");
    files.write("usr/icons/hicolor/s/mail.png", make_png(24, 24, 0xffff0000));
    const auto own = files.write("app/chat.png", make_png(24, 24, 0xff00ff00));
    const auto pixels = pixels_of(24, 24, 0xff0000ff);

    const auto in_theme = Picture::create({.icon = "mail", .pixels = pixels});
    const auto in_folder =
        Picture::create({.icon = "chat", .folder = files.path() + "/app", .pixels = pixels});
    const auto nowhere = Picture::create({.icon = "nowhere", .pixels = pixels});
    const auto as_file =
        Picture::create({.icon = "nowhere", .file = bytes_of(make_png(24, 24, 0xffffffff))});
    const auto by_path = Picture::create({.icon = own, .pixels = pixels});
    const auto lost_path = Picture::create({.icon = files.path() + "/no.png", .pixels = pixels});
    const auto nothing = Picture::create({.icon = "nowhere"});
    const auto odd = Picture::create({.icon = "../mail", .pixels = pixels});
    std::vector<Handle> shown;
    for (const auto &picture :
         {in_theme, in_folder, nowhere, as_file, by_path, lost_path, nothing, odd}) {
        shown.push_back(request(picture->name()));
    }
    until([&] {
        return std::ranges::none_of(
            shown, [](const Handle &handle) { return handle.state() == State::loading; });
    });
    const std::vector<std::uint32_t> colors{0xffff0000, 0xff00ff00, 0xff0000ff, 0xffffffff,
                                            0xff00ff00, 0xff0000ff, 0,          0xff0000ff};
    for (std::size_t i = 0; i < shown.size(); ++i) {
        EXPECT_EQ(middle(shown[i]), colors[i]) << i << " " << shown[i].error();
    }
    EXPECT_EQ(shown[6].state(), State::missing);
    // Everything that had to be looked up has told its user once.
    EXPECT_EQ(changes, 7);

    // As a picture of any size, an icon needs one.
    const auto large = request({.source = in_theme->name(), .fit = Fit::contain});
    until_loaded(large);
    EXPECT_EQ(large.picture()->width, 48);

    // Another theme may have it, and then it is better than the pixels.
    files.write("usr/icons/Other/s/nowhere.png", make_png(24, 24, 0xff123456));
    until_helper_gone();
    cache().set_icon_theme("Other");
    until([&] { return middle(shown[2]) == 0xff123456U && middle(shown[3]) == 0xff123456U; });
    until([&] { return shown[0].state() == State::ready; });
    EXPECT_EQ(middle(shown[0]), 0xffff0000U);
    EXPECT_EQ(middle(shown[5]), 0xff0000ffU);
}

TEST_F(CacheTest, OddPicturesInMemoryAreErrors) {
    for (const auto *name : {"memory:", "memory:x", "memory:999999", "memory:/etc/passwd"}) {
        EXPECT_EQ(request(name).state(), State::missing) << name;
    }
    const auto lies = std::make_shared<minnow::Pixels>(
        minnow::Pixels{.width = 100, .height = 100, .data = {1, 2, 3}});
    const auto negative =
        std::make_shared<minnow::Pixels>(minnow::Pixels{.width = -5, .height = 100, .data = {}});
    const auto huge = std::make_shared<minnow::Pixels>(
        minnow::Pixels{.width = 1 << 30, .height = 1 << 30, .data = {}});
    for (const auto &pixels : {lies, negative, huge}) {
        const auto picture = Picture::create({.pixels = pixels});
        const auto handle = request(picture->name());
        EXPECT_EQ(handle.state(), State::failed);
        EXPECT_FALSE(handle.error().empty());
    }
    const auto empty = Picture::create({});
    EXPECT_EQ(request(empty->name()).state(), State::missing);
    EXPECT_EQ(starts(), 0);
}

} // namespace
} // namespace minnow::image
