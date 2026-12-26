#include "fixture.hpp"

#include "base/errand.hpp"
#include "support/drives.hpp"

namespace minnow::shell {
namespace {

using StartTest = ShellTest;

TEST_F(StartTest, WaitsLongerForDrives) {
    minnow::testing::with_drives(folder.string(), [&](minnow::testing::Drives &drives) {
        std::ofstream(drives.live + "/note") << "text";
        drive_patience = 0ms;
        start_patience = 20s;
        start("print(require('minnow.files').read('" + drives.live + "/note'))");
        EXPECT_EQ(messages, std::vector<std::string>{"text"});
        EXPECT_EQ(drive_patience, 0ms);
    });
}

} // namespace
} // namespace minnow::shell
