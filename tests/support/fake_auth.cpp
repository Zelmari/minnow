// Takes the place of minnow-auth and does what MINNOW_FAKE_AUTH says, one step
// after the other:
//
//     hPassword:|read|y|exit 0
//
// A step that starts with a letter from auth::Kind is a message.

#include "auth/protocol.hpp"

#include <array>
#include <csignal>
#include <cstdlib>
#include <fcntl.h>
#include <string>
#include <string_view>
#include <unistd.h>

namespace {

using namespace minnow::auth;

void write_all(std::string_view text) {
    while (!text.empty()) {
        const auto size = write(messages_fd, text.data(), text.size());
        if (size <= 0) {
            _exit(9);
        }
        text.remove_prefix(static_cast<std::size_t>(size));
    }
}

std::string message(char kind, std::string_view text) {
    std::string result{kind, static_cast<char>(text.size() & 0xff),
                       static_cast<char>(text.size() >> 8)};
    return result += text;
}

std::string read_answer() {
    std::array<unsigned char, 2> length{};
    std::string answer;
    if (read(answers_fd, length.data(), 2) == 2) {
        answer.resize(length[0] | std::size_t{length[1]} << 8);
        if (read(answers_fd, answer.data(), answer.size()) < static_cast<ssize_t>(answer.size())) {
            _exit(9);
        }
    }
    return answer;
}

} // namespace

int main() {
    const char *given = std::getenv("MINNOW_FAKE_AUTH");
    std::string_view steps = given == nullptr ? "" : given;
    std::string answer;
    while (!steps.empty()) {
        const std::string step(steps.substr(0, steps.find('|')));
        steps.remove_prefix(std::min(step.size() + 1, steps.size()));
        if (step == "read") {
            answer = read_answer();
        } else if (step.starts_with("expect ")) {
            if (answer != step.substr(7)) {
                write_all(message('n', ""));
                return 1;
            }
        } else if (step == "echo") {
            write_all(message('i', "got " + answer));
        } else if (step.starts_with("exit ")) {
            return std::atoi(step.c_str() + 5);
        } else if (step.starts_with("wait ")) {
            usleep(static_cast<useconds_t>(std::atoi(step.c_str() + 5)) * 1000);
        } else if (step.starts_with("touch ")) {
            close(open(step.c_str() + 6, O_WRONLY | O_CREAT | O_CLOEXEC, 0600));
        } else if (step == "half") {
            write_all(message('y', "").substr(0, 2));
        } else if (step == "flood") {
            for (;;) {
                write_all(message('i', std::string(500, 'x')));
            }
        } else if (step == "hang") {
            std::signal(SIGTERM, SIG_IGN);
            for (;;) {
                pause();
            }
        } else if (step == "die") {
            std::raise(SIGKILL);
        } else if (step == "close") {
            close(messages_fd);
        } else if (step == "huge") {
            write_all("i\xff\xff");
        } else {
            write_all(message(step[0], std::string_view(step).substr(1)));
        }
    }
    return 1;
}
