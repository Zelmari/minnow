#include "fixture.hpp"

#include "base/errand.hpp"
#include "support/drives.hpp"
#include "support/slow_folder.hpp"

namespace minnow::shell {
namespace {

using StartTest = ShellTest;

TEST_F(StartTest, WaitsLongerForDrives) {
    minnow::testing::with_drives(folder.string(), [&](minnow::testing::Drives &drives) {
        std::ofstream(drives.live + "/note") << "text";
        drive_patience = 0ms;
        disk_patience = 20s;
        start("print(require('minnow.files').read('" + drives.live + "/note'))");
        EXPECT_EQ(messages, std::vector<std::string>{"text"});
        EXPECT_EQ(drive_patience, 0ms);
    });
}

// get, change and set, all with the default that a config has for new users.
TEST_F(StartTest, SettingsThatComeLateAreNotLost) {
    minnow::testing::with_drives(folder.string(), [&](minnow::testing::Drives &drives) {
        const auto file = folder / "real/minnow/settings.json";
        std::filesystem::create_directories(file.parent_path());
        std::ofstream(file) << R"({"pins": ["a", "b"]})";
        setenv("XDG_STATE_HOME", drives.dead.c_str(), 1);
        drive_patience = disk_patience = 50ms;
        {
            minnow::testing::SlowFolder drive(drives.connection.get(), folder / "real");
            drive.hang();
            start("local minnow = require('minnow')\n"
                  "local settings = require('minnow.settings')\n"
                  "local pins = settings.get('pins', {})\n"
                  "print(#pins)\n"
                  "minnow.command('pin', function()\n"
                  "  table.insert(pins, 'c')\n"
                  "  settings.set('pins', pins)\n"
                  "end)\n");
            EXPECT_EQ(messages, std::vector<std::string>{"0"});
            const auto refused = shell->config()->engine().run_command("pin", {});
            ASSERT_FALSE(refused);
            EXPECT_TRUE(refused.error().message.contains("Nothing was saved"))
                << refused.error().message;
            drive.go_on();
            until([&] { return shell->reloads() == 2; });
            EXPECT_EQ(messages.back(), "2");
            EXPECT_TRUE(shell->config()->engine().run_command("pin", {}));
            shell.reset();
            EXPECT_EQ(std::string(std::istreambuf_iterator<char>(std::ifstream(file).rdbuf()), {}),
                      "{\n  \"pins\": [\"a\",\"b\",\"c\"]\n}\n");
        }
        drives.connection.reset();
    });
}

// The first start of a config that saves something while it loads.
TEST_F(StartTest, ConfigThatCouldNotSaveIsLoadedAgain) {
    minnow::testing::with_drives(folder.string(), [&](minnow::testing::Drives &drives) {
        std::filesystem::create_directories(folder / "real/minnow");
        setenv("XDG_STATE_HOME", drives.dead.c_str(), 1);
        drive_patience = disk_patience = 50ms;
        {
            minnow::testing::SlowFolder drive(drives.connection.get(), folder / "real");
            drive.hang();
            start("local settings = require('minnow.settings')\n"
                  "if not settings.get('id') then settings.set('id', 'new') end\n"
                  "print(settings.get('id'))\n");
            EXPECT_EQ(shell->config(), nullptr);
            drive.go_on();
            until([&] { return shell->config() != nullptr; });
            EXPECT_EQ(messages.back(), "new");
            shell.reset();
        }
        drives.connection.reset();
        messages.clear();
    });
}

} // namespace
} // namespace minnow::shell
