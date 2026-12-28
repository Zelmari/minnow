#include "support/slow_folder.hpp"

#include <cstdio>
#include <iostream>
#include <string>
#include <sys/mount.h>

// dead-drive FOLDER PLACE: shows a folder at another place, like a network drive that
// does not answer. It does after a line with "answer", and ends with its input. Needs root.
int main(int argc, char **argv) {
    if (argc != 3) {
        return 2;
    }
    minnow::Fd connection(open("/dev/fuse", O_RDWR | O_CLOEXEC | O_NONBLOCK));
    const auto options = "fd=" + std::to_string(connection.get()) +
                         ",rootmode=40000,user_id=0,group_id=0,allow_other";
    if (!connection ||
        mount("dead-drive", argv[2], "fuse", MS_NOSUID | MS_NODEV, options.c_str()) != 0) {
        std::perror("dead-drive");
        return 1;
    }
    {
        minnow::testing::SlowFolder drive(connection.get(), argv[1]);
        drive.hang();
        std::puts("ready");
        std::fflush(stdout);
        for (std::string line; std::getline(std::cin, line);) {
            if (line == "answer") {
                drive.go_on();
            } else if (line == "hang") {
                drive.hang();
            }
        }
        umount2(argv[2], MNT_DETACH);
    }
    return 0;
}
