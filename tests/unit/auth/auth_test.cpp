#include "auth/protocol.hpp"
#include "base/fd.hpp"
#include "support/memory_search.hpp"

#include <array>
#include <cstdlib>
#include <fcntl.h>
#include <filesystem>
#include <fstream>
#include <gtest/gtest.h>
#include <optional>
#include <poll.h>
#include <pwd.h>
#include <spawn.h>
#include <string>
#include <sys/ptrace.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

namespace minnow::auth {
namespace {

struct Message {
    Kind kind;
    std::string text;
    bool operator==(const Message &) const = default;
};
void PrintTo(const Message &message, std::ostream *out) {
    *out << static_cast<char>(message.kind) << " \"" << message.text << '"';
}

// Runs the real program, with PAM files and a PAM module of our own. Nothing here
// gets near the accounts of this computer.
class AuthTest : public testing::Test {
  protected:
    void SetUp() override {
        std::string pattern = testing::TempDir() + "minnow-auth-XXXXXX";
        ASSERT_NE(mkdtemp(pattern.data()), nullptr);
        folder = pattern;
    }
    void TearDown() override {
        if (pid > 0) {
            kill(pid, SIGKILL);
            waitpid(pid, nullptr, 0);
        }
        std::filesystem::remove_all(folder);
    }

    // Each line is what the module does.
    void start(const std::vector<std::string> &lines) {
        std::ofstream file(folder / "minnow-lock");
        for (const auto &line : lines) {
            file << "auth required " MINNOW_PAM_ACTOR " " << line << '\n';
        }
        file.close();
        launch();
    }
    void launch(std::vector<std::string> arguments = {}) {
        std::array<int, 2> to{};
        std::array<int, 2> from{};
        ASSERT_EQ(pipe2(to.data(), O_CLOEXEC), 0);
        ASSERT_EQ(pipe2(from.data(), O_CLOEXEC), 0);
        const Fd their_input(to[0]);
        const Fd their_output(from[1]);
        input.reset(to[1]);
        output.reset(from[0]);
        posix_spawn_file_actions_t files;
        posix_spawn_file_actions_init(&files);
        // In this order, because the pipes may have these numbers already.
        const Fd high(fcntl(their_output.get(), F_DUPFD_CLOEXEC, 10));
        posix_spawn_file_actions_adddup2(&files, their_input.get(), answers_fd);
        posix_spawn_file_actions_adddup2(&files, high.get(), messages_fd);
        setenv("MINNOW_TEST_PAM", folder.c_str(), 1);
        arguments.insert(arguments.begin(), "minnow-auth");
        std::vector<char *> pointers;
        for (auto &argument : arguments) {
            pointers.push_back(argument.data());
        }
        pointers.push_back(nullptr);
        ASSERT_EQ(posix_spawn(&pid, MINNOW_AUTH, &files, nullptr, pointers.data(), environ), 0);
        posix_spawn_file_actions_destroy(&files);
    }

    bool read_exactly(char *into, std::size_t size) const {
        while (size > 0) {
            pollfd item{.fd = output.get(), .events = POLLIN, .revents = 0};
            if (poll(&item, 1, 20000) != 1) {
                ADD_FAILURE() << "minnow-auth says nothing";
                return false;
            }
            const auto got = read(output.get(), into, size);
            if (got <= 0) {
                return false;
            }
            into += got;
            size -= static_cast<std::size_t>(got);
        }
        return true;
    }
    std::optional<Message> next() const {
        std::array<char, header_size> header{};
        if (!read_exactly(header.data(), header.size())) {
            return std::nullopt;
        }
        const auto size = static_cast<std::size_t>(static_cast<unsigned char>(header[1])) |
                          static_cast<std::size_t>(static_cast<unsigned char>(header[2])) << 8;
        Message result{static_cast<Kind>(header[0]), std::string(size, '\0')};
        EXPECT_LE(size, text_limit);
        return read_exactly(result.text.data(), size) ? std::optional(result) : std::nullopt;
    }
    void answer(const std::string &text) const {
        std::string message{static_cast<char>(text.size() & 0xff),
                            static_cast<char>(text.size() >> 8)};
        message += text;
        ASSERT_EQ(write(input.get(), message.data(), message.size()),
                  static_cast<ssize_t>(message.size()));
    }
    int exit_code() {
        int status = 0;
        EXPECT_EQ(waitpid(std::exchange(pid, 0), &status, 0) > 0, true);
        return WIFEXITED(status) ? WEXITSTATUS(status) : -WTERMSIG(status);
    }

    std::filesystem::path folder;
    pid_t pid = 0;
    Fd input, output;
};

TEST_F(AuthTest, AcceptsTheRightPassword) {
    start({"[ask=Password: ] expect=open-sesame"});
    EXPECT_EQ(next(), (Message{Kind::ask_hidden, "Password: "}));
    answer("open-sesame");
    EXPECT_EQ(next(), (Message{Kind::accepted, ""}));
    EXPECT_EQ(next(), std::nullopt);
    EXPECT_EQ(exit_code(), 0);
}

TEST_F(AuthTest, RefusesAWrongOne) {
    for (const std::string wrong : {"open-sesam", "open-sesame ", "", "Open-Sesame"}) {
        start({"[ask=Password: ] expect=open-sesame"});
        next();
        answer(wrong);
        EXPECT_EQ(next(), (Message{Kind::refused, ""})) << wrong;
        EXPECT_EQ(exit_code(), 1);
    }
}

TEST_F(AuthTest, TakesLongAndStrangePasswords) {
    const std::string longest(answer_limit, 'x');
    start({"ask=? expect=" + longest});
    next();
    answer(longest);
    EXPECT_EQ(next()->kind, Kind::accepted);
    EXPECT_EQ(exit_code(), 0);

    start({"ask=? expect=Käse→🧀"});
    next();
    answer("Käse→🧀");
    EXPECT_EQ(next()->kind, Kind::accepted);
    EXPECT_EQ(exit_code(), 0);
}

TEST_F(AuthTest, DoesNotShortenAnswers) {
    // PAM would only see what is before the zero.
    start({"ask=? expect=right"});
    next();
    answer(std::string("right\0wrong", 11));
    EXPECT_NE(next()->kind, Kind::accepted);
    EXPECT_NE(exit_code(), 0);

    start({"ask=? expect=" + std::string(answer_limit, 'x')});
    next();
    answer(std::string(answer_limit + 1, 'x'));
    EXPECT_NE(next()->kind, Kind::accepted);
    EXPECT_NE(exit_code(), 0);
}

TEST_F(AuthTest, PassesOnEverythingThatModulesAskAndSay) {
    start({"[say=Look at the camera] [complain=It is dark] [ask=Password: ] expect=a",
           "[see=Code: ] expect=123 [ask=Name of your cat?] expect="});
    EXPECT_EQ(next(), (Message{Kind::info, "Look at the camera"}));
    EXPECT_EQ(next(), (Message{Kind::error, "It is dark"}));
    EXPECT_EQ(next(), (Message{Kind::ask_hidden, "Password: "}));
    answer("a");
    EXPECT_EQ(next(), (Message{Kind::ask_visible, "Code: "}));
    answer("123");
    EXPECT_EQ(next(), (Message{Kind::ask_hidden, "Name of your cat?"}));
    answer("");
    EXPECT_EQ(next(), (Message{Kind::accepted, ""}));
    EXPECT_EQ(exit_code(), 0);
}

TEST_F(AuthTest, CutsLongMessages) {
    start({"say=" + std::string(700, 'x')});
    EXPECT_EQ(next(), (Message{Kind::info, std::string(text_limit, 'x')}));
    EXPECT_EQ(next(), (Message{Kind::accepted, ""}));
    EXPECT_EQ(exit_code(), 0);
}

TEST_F(AuthTest, EndsWhenNobodyAnswers) {
    // Modules such as pam_faillock would count it as a wrong password.
    const auto counted = folder / "counted";
    setenv("MINNOW_TEST_COUNT", counted.c_str(), 1);
    start({"[ask=Password: ]"});
    next();
    input.reset();
    EXPECT_EQ(next(), std::nullopt);
    EXPECT_NE(exit_code(), 0);
    EXPECT_FALSE(std::filesystem::exists(counted));

    // The same when only half of an answer comes, or nobody hears the question.
    start({"[ask=Password: ]"});
    next();
    ASSERT_EQ(write(input.get(), "\x05\0ab", 4), 4);
    input.reset();
    EXPECT_EQ(next(), std::nullopt);
    EXPECT_NE(exit_code(), 0);
    start({"wait=100 [ask=Password: ]"});
    output.reset();
    EXPECT_NE(exit_code(), 0);
    EXPECT_FALSE(std::filesystem::exists(counted));

    // This one is counted, which shows that the test would notice.
    start({"[ask=Password: ]"});
    next();
    answer(std::string("a\0b", 3));
    EXPECT_NE(next()->kind, Kind::accepted);
    EXPECT_NE(exit_code(), 0);
    EXPECT_TRUE(std::filesystem::exists(counted));
    unsetenv("MINNOW_TEST_COUNT");
}

TEST_F(AuthTest, SaysWhenNothingCouldBeChecked) {
    start({"result=9"}); // PAM_AUTHINFO_UNAVAIL
    const auto message = next();
    EXPECT_EQ(message->kind, Kind::failed);
    EXPECT_FALSE(message->text.empty());
    EXPECT_NE(exit_code(), 0);
}

TEST_F(AuthTest, RefusesEverythingWithoutAPamFile) {
    launch();
    const auto message = next();
    EXPECT_TRUE(message->kind == Kind::failed || message->kind == Kind::refused);
    EXPECT_NE(exit_code(), 0);
}

// A module can end the whole program, even with the exit code for success.
TEST_F(AuthTest, ModulesCannotAcceptByLeaving) {
    start({"leave"});
    EXPECT_EQ(next(), std::nullopt);
    EXPECT_EQ(exit_code(), 0);
    start({"crash"});
    EXPECT_EQ(next(), std::nullopt);
    EXPECT_EQ(exit_code(), -SIGKILL);
}

TEST_F(AuthTest, ModulesCannotAcceptByPrinting) {
    start({"print=y00 result=7"});
    EXPECT_EQ(next(), (Message{Kind::refused, ""}));
    EXPECT_EQ(exit_code(), 1);
}

TEST_F(AuthTest, OtherProgramsDoNotGetThePipes) {
    start({"descriptors"});
    EXPECT_EQ(next(), (Message{Kind::info, "0 1 2 "}));
    EXPECT_EQ(exit_code(), 0);
}

TEST_F(AuthTest, RefusesAnotherUser) {
    start({"user=" + std::string(getuid() == 0 ? "nobody" : "root")});
    EXPECT_EQ(next(), (Message{Kind::refused, ""}));
    EXPECT_NE(exit_code(), 0);
}

TEST_F(AuthTest, OverwritesThePassword) {
    if (!test::can_search_memory) {
        GTEST_SKIP() << "the address sanitizer has memory that cannot be read";
    }
    // malloc itself overwrites the beginning of what is freed, so look for the end.
    const std::string password = "a long password with open-sesame";
    // While a module has it, it can be found.
    start({"[ask=Password: ] search=emases-nepo"});
    next();
    answer(password);
    const auto kept = next();
    EXPECT_EQ(kept->kind, Kind::info);
    EXPECT_NE(kept->text, "found 0");
    exit_code();

    for (const std::string module : {"token search=emases-nepo", "drop=? search=emases-nepo"}) {
        start({module});
        next();
        answer(password);
        EXPECT_EQ(next(), (Message{Kind::info, "found 0"})) << module;
        EXPECT_EQ(next(), (Message{Kind::accepted, ""}));
        EXPECT_EQ(exit_code(), 0);
    }
}

// The id that root has here. In a user namespace without it, files of root show
// the kernel's overflow id.
uid_t root_here() {
    std::ifstream map("/proc/self/uid_map");
    for (uid_t inside = 0, outside = 0, count = 0; map >> inside >> outside >> count;) {
        if (outside == 0 && count > 0) {
            return inside;
        }
    }
    uid_t overflow = 65534;
    std::ifstream("/proc/sys/kernel/overflowuid") >> overflow;
    return overflow;
}

TEST_F(AuthTest, NobodyCanLookIntoIt) {
    start({"[ask=Password: ]"});
    next();
    const auto process = "/proc/" + std::to_string(pid);
    // Files of a process that is closed to others belong to root.
    struct stat status{};
    ASSERT_EQ(stat((process + "/mem").c_str(), &status), 0);
    EXPECT_EQ(status.st_uid, root_here());
    if (getuid() != 0) {
        EXPECT_LT(open((process + "/mem").c_str(), O_RDONLY | O_CLOEXEC), 0);
    }
    std::ifstream limits(process + "/limits");
    for (std::string line; std::getline(limits, line);) {
        if (line.starts_with("Max core file size")) {
            EXPECT_TRUE(line.contains("0                    0")) << line;
        }
    }
}

// It closes itself to others, but only after it has started. Until then somebody
// could take a copy of the pipe that the password comes through.
TEST_F(AuthTest, NobodyCanLookIntoItWhenItStarts) {
    if (getuid() == 0) {
        GTEST_SKIP() << "root can look into everything";
    }
    using std::filesystem::perms;
    const auto program = folder / "minnow-auth";
    std::filesystem::copy_file(MINNOW_AUTH, program);
    // As it is installed, except that there the file belongs to root.
    const auto installed = perms::owner_exec | perms::group_exec | perms::others_exec;
    for (const bool readable : {true, false}) {
        std::filesystem::permissions(program, readable ? installed | perms::owner_read : installed);
        pid = fork();
        if (pid == 0) {
            // Stops it right after it has started.
            ptrace(PTRACE_TRACEME, 0, nullptr, nullptr);
            execl(program.c_str(), "minnow-auth", nullptr);
            _exit(127);
        }
        int status = 0;
        ASSERT_EQ(waitpid(pid, &status, 0), pid);
        ASSERT_TRUE(WIFSTOPPED(status));
        const Fd input_copy(
            open(("/proc/" + std::to_string(pid) + "/fd/0").c_str(), O_PATH | O_CLOEXEC));
        EXPECT_EQ(static_cast<bool>(input_copy), readable);
        kill(pid, SIGKILL);
        waitpid(std::exchange(pid, 0), &status, 0);
    }
}

TEST_F(AuthTest, IsOnlyForTheLockScreen) {
    launch({"--user=root"});
    EXPECT_EQ(next(), std::nullopt);
    EXPECT_EQ(exit_code(), 2);
}

} // namespace
} // namespace minnow::auth
