// Takes the place of minnow-lock, but locks nothing. Its folder says what it does:
//
//     starts   gets a line with the options of each start
//     mode     "refuse", "crash", "hang" or anything else, which works
//     end      ends the lock as the password would, once it exists
//     linger   as long as it exists, the program stays after the end of the lock
//     unlocked appears if it was unlocked through --unlock-fd

#include "base/session.hpp"

#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <poll.h>
#include <string>
#include <string_view>
#include <unistd.h>

int main(int count, char **arguments) {
    const std::filesystem::path folder = std::getenv("MINNOW_FAKE_LOCK");
    std::string line;
    bool may_unlock = false;
    for (int i = 1; i < count; ++i) {
        line += std::string(i > 1 ? " " : "") + arguments[i];
        may_unlock = may_unlock || std::string_view(arguments[i]) == "--unlock-fd";
    }
    std::ofstream(folder / "starts", std::ios::app) << line << std::endl;
    std::string mode;
    std::ifstream(folder / "mode") >> mode;
    if (mode == "refuse") {
        constexpr std::string_view text = "minnow-lock: Somebody else has locked it\n";
        return write(2, text.data(), text.size()) > 0 ? 3 : 1;
    }
    if (mode == "crash") {
        std::abort();
    }
    minnow::Fd lock;
    if (mode != "hang") {
        lock = minnow::announce_lock();
        if (!lock || write(1, "\n", 1) != 1) {
            return 1;
        }
    }
    alarm(60); // if the test is gone
    while (!std::filesystem::exists(folder / "end")) {
        pollfd input{.fd = may_unlock ? 0 : -1, .events = POLLIN, .revents = 0};
        poll(&input, 1, 10);
        if (input.revents != 0) {
            char byte = 0;
            if (read(0, &byte, 1) == 1) {
                std::ofstream(folder / "unlocked") << byte;
                return 0;
            }
            may_unlock = false;
        }
    }
    lock.reset();
    while (std::filesystem::exists(folder / "linger")) {
        poll(nullptr, 0, 10);
    }
    return 0;
}
