#include "base/process.hpp"

#include "../support/loop_fixture.hpp"
#include "base/errand.hpp"
#include "base/files.hpp"
#include "support/drives.hpp"

#include <algorithm>
#include <charconv>
#include <csignal>
#include <fcntl.h>
#include <sys/resource.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

namespace minnow {
namespace {

using namespace std::chrono_literals;

class ProcessTest : public testing::LoopFixture {
  protected:
    // Runs a line of shell to its end and returns how it ended.
    Exit run(const std::string &line, Process::Options options = {}, Command command = {}) {
        command.arguments = {"/bin/sh", "-c", line};
        options.collect = true;
        std::optional<Exit> result;
        options.on_exit = [&](Exit exit) { result = std::move(exit); };
        auto process = commands.start(command, std::move(options));
        EXPECT_TRUE(process) << process.error().message;
        EXPECT_TRUE(until([&] { return result.has_value(); }));
        EXPECT_FALSE(process->running());
        return result.value_or(Exit{});
    }

    // The process ID a script wrote to a file, once it has.
    pid_t pid_from(const std::string &file) {
        pid_t pid = 0;
        EXPECT_TRUE(until([&] {
            const auto text = text_of(file);
            std::from_chars(text.data(), text.data() + text.size(), pid);
            return pid != 0 && text.ends_with('\n');
        }));
        return pid;
    }

    static bool alive(pid_t pid) {
        // A killed process whose parent has not looked yet is dead, too. And one
        // that ends while this reads, which is an error then.
        const auto stat = read_file("/proc/" + std::to_string(pid) + "/stat");
        return stat && !stat->contains(") Z ");
    }

    static bool has_children() {
        siginfo_t info{};
        return waitid(P_ALL, 0, &info, WEXITED | WNOHANG | WNOWAIT) == 0;
    }

    Commands commands{*loop};
};

TEST_F(ProcessTest, NoDriveHoldsUpAStart) {
    testing::with_drives(folder, [&](testing::Drives &drives) {
        const char *const path_before = std::getenv("PATH");
        const std::string before = path_before ? path_before : "/usr/bin";
        const auto program = drives.live + "/hello";
        std::ofstream(program) << "#!/bin/sh\necho hello > " << path("said") << "\n";
        chmod(program.c_str(), 0755);
        const auto message = [&](const Command &command) {
            const auto result = commands.launch(command);
            return result ? "it started" : result.error().message;
        };
        const std::string answer = " does not answer";

        drive_patience = 20s;
        setenv("PATH", (drives.live + ":" + before).c_str(), 1);
        ASSERT_EQ(message({.arguments = {"hello"}, .folder = drives.live}), "it started");
        ASSERT_TRUE(until([&] { return text_of(path("said")) == "hello\n"; }));

        drive_patience = 100ms;
        setenv("PATH", (drives.dead + "/bin:" + before).c_str(), 1);
        EXPECT_EQ(message({.arguments = {"true"}}), "it started");
        EXPECT_EQ(message({.arguments = {"no-such-program"}}),
                  "Could not start no-such-program: The drive with " + drives.dead +
                      "/bin/no-such-program" + answer);
        EXPECT_EQ(message({.arguments = {drives.dead + "/a"}}), "Could not start " + drives.dead +
                                                                    "/a: The drive with " +
                                                                    drives.dead + "/a" + answer);
        EXPECT_EQ(message({.arguments = {"true"}, .folder = drives.dead}),
                  "Could not start true in " + drives.dead + ": The drive with " + drives.dead +
                      answer);
    });
}

TEST_F(ProcessTest, NeverStartsAnotherProgramThanTheUsersOwn) {
    testing::with_drives(folder, [&](testing::Drives &) {
        chmod(put("mine/true", "#!/bin/sh\n").c_str(), 0755);
        // The kernel does not remember where this leads, like after a new start.
        const auto asleep = "/proc/self/root" + path("mine");
        const char *const before = std::getenv("PATH");
        setenv("PATH", (asleep + ":" + (before ? before : "/usr/bin")).c_str(), 1);
        disk_patience = drive_patience = 0ms;
        const auto result = commands.launch({.arguments = {"true"}});
        ASSERT_FALSE(result);
        EXPECT_EQ(result.error().message, "Could not start true: The disk with " + asleep +
                                              "/true takes too long to answer. Try again in a "
                                              "moment");
        disk_patience = 20s;
        ASSERT_TRUE(until([&] { return find_program("true") == asleep + "/true"; }));
    });
}

TEST_F(ProcessTest, FindsProgramsLikeAShell) {
    const char *const path_before = std::getenv("PATH");
    const std::string before = path_before ? path_before : "/usr/bin";
    for (const std::string name : {"a/tool", "b/tool", "b/other", "own"}) {
        chmod(put(name, "#!/bin/sh\n").c_str(), 0755);
    }
    put("a/other", "not a program");
    std::filesystem::create_directories(path("a/folder"));
    setenv("PATH", (path("a") + "::" + path("b")).c_str(), 1);
    EXPECT_EQ(find_program("tool"), path("a/tool"));
    EXPECT_EQ(find_program("other"), path("b/other"));
    EXPECT_EQ(find_program("own", folder), "./own");
    EXPECT_EQ(find_program("a/tool", folder), "a/tool");
    EXPECT_EQ(find_program(path("a/tool")), path("a/tool"));
    for (const std::string name : {"none", "folder", "own", "a/none", ""}) {
        EXPECT_FALSE(find_program(name)) << name;
    }
    setenv("PATH", before.c_str(), 1);
}

TEST_F(ProcessTest, CollectsOutputErrorsAndExitCode) {
    const auto exit = run("echo out; echo err >&2; exit 3");
    EXPECT_EQ(exit.output, "out\n");
    EXPECT_EQ(exit.errors, "err\n");
    EXPECT_EQ(exit.code, 3);
    EXPECT_EQ(exit.signal, 0);
    EXPECT_FALSE(exit.ok());
    EXPECT_FALSE(has_children());
}

TEST_F(ProcessTest, ReportsTheSignalThatEndedIt) {
    const auto exit = run("kill -KILL $$");
    EXPECT_EQ(exit.code, -1);
    EXPECT_EQ(exit.signal, SIGKILL);
}

TEST_F(ProcessTest, DoesNotUseAShell) {
    std::string output;
    bool ended = false;
    auto process = commands.start({.arguments = {"printf", "%s|", "$HOME; ls", "*", ""}},
                                  {.on_line = [&](std::string_view line) { output = line; },
                                   .on_exit = [&](const Exit &) { ended = true; }});
    ASSERT_TRUE(process) << process.error().message;
    ASSERT_TRUE(until([&] { return ended; }));
    EXPECT_EQ(output, "$HOME; ls|*||");
}

TEST_F(ProcessTest, ExplainsWhyAProgramDidNotStart) {
    const auto message = [&](Command command) {
        const auto process = commands.start(command, {});
        return process ? std::string("started") : process.error().message;
    };
    EXPECT_EQ(message({}), "Could not start a program: the command is empty");
    EXPECT_EQ(message({.arguments = {"no-such-program"}}),
              "Could not start no-such-program: there is no such program");
    EXPECT_EQ(message({.arguments = {"true"}, .folder = path("missing")}),
              "Could not start true in " + path("missing") + ": No such file or directory");
    EXPECT_EQ(message({.arguments = {folder}}),
              "Could not start " + folder + ": Permission denied");
    EXPECT_EQ(message({.arguments = {"true", std::string("a\0b", 3)}}),
              "Could not start true: an argument contains a zero byte");
    EXPECT_EQ(message({.arguments = {"true"}, .environment = {{"A=B", "c"}}}),
              "Could not start true: \"A=B\" is not a valid environment variable");
    EXPECT_FALSE(has_children());
}

TEST_F(ProcessTest, SplitsLines) {
    std::vector<std::string> lines;
    std::vector<std::string> errors;
    bool ended = false;
    auto process = commands.start(
        Command::shell("printf 'a\\n\\nb'; sleep 0.05; printf 'c\\nlast'; echo oops >&2"),
        {.on_line = [&](std::string_view line) { lines.emplace_back(line); },
         .on_error_line = [&](std::string_view line) { errors.emplace_back(line); },
         .on_exit =
             [&](const Exit &exit) {
                 ended = true;
                 EXPECT_EQ(lines.size(), 4U) << "every line comes before the end";
                 EXPECT_EQ(exit.output, "") << "nothing is collected without asking";
             }});
    ASSERT_TRUE(process);
    ASSERT_TRUE(until([&] { return ended; }));
    EXPECT_EQ(lines, (std::vector<std::string>{"a", "", "bc", "last"}));
    EXPECT_EQ(errors, std::vector<std::string>{"oops"});
}

TEST_F(ProcessTest, CutsLongLines) {
    std::vector<std::size_t> sizes;
    bool ended = false;
    auto process =
        commands.start(Command::shell("head -c 200000 /dev/zero | tr '\\0' x; echo; echo short"),
                       {.on_line = [&](std::string_view line) { sizes.push_back(line.size()); },
                        .on_exit = [&](const Exit &) { ended = true; }});
    ASSERT_TRUE(process);
    ASSERT_TRUE(until([&] { return ended; }));
    EXPECT_EQ(sizes, (std::vector<std::size_t>{limits::command_line, 5}));
}

TEST_F(ProcessTest, ThrowsAwayWhatIsTooMuch) {
    const auto exit =
        run("head -c 1000000 /dev/zero; echo end >&2; exit 3", {.output_limit = 100000});
    EXPECT_TRUE(exit.too_much_output);
    EXPECT_EQ(exit.output.size(), 100000U);
    EXPECT_EQ(exit.errors, "end\n");
    EXPECT_EQ(exit.code, 3) << "it was not stopped";

    const auto exact = run("head -c 1000 /dev/zero", {.output_limit = 1000});
    EXPECT_FALSE(exact.too_much_output);
    EXPECT_TRUE(exact.ok());
}

TEST_F(ProcessTest, StopsAfterTheTimeLimit) {
    const auto start = Loop::Clock::now();
    const auto exit = run("echo before; sleep 1000", {.time_limit = 100ms});
    EXPECT_GE(Loop::Clock::now() - start, 100ms);
    EXPECT_TRUE(exit.timed_out);
    EXPECT_EQ(exit.signal, SIGTERM);
    EXPECT_EQ(exit.output, "before\n");
    EXPECT_FALSE(run("true", {.time_limit = 1h}).timed_out);
}

TEST_F(ProcessTest, WritesInput) {
    std::optional<Exit> result;
    auto process = commands.start(
        Command::shell("cat"),
        {.on_exit = [&](Exit exit) { result = std::move(exit); }, .collect = true, .input = true});
    ASSERT_TRUE(process);
    // More than a pipe holds, so it has to be written in several turns.
    const std::string text(500000, 'x');
    ASSERT_TRUE(process->write(text));
    ASSERT_TRUE(process->write("end"));
    process->close_input();
    EXPECT_FALSE(process->write("too late"));
    ASSERT_TRUE(until([&] { return result.has_value(); }));
    EXPECT_EQ(result->output, text + "end");
    EXPECT_FALSE(process->write("gone"));
}

TEST_F(ProcessTest, RefusesInputThatIsNotRead) {
    auto process = commands.start(Command::shell("sleep 1000"), {.input = true});
    ASSERT_TRUE(process);
    const std::string text(limits::message, 'x');
    ASSERT_TRUE(process->write(text));
    const auto result = process->write(text);
    ASSERT_FALSE(result);
    EXPECT_EQ(result.error().code, EAGAIN);
}

TEST_F(ProcessTest, SurvivesAProgramThatClosesItsInput) {
    auto process = commands.start(Command::shell("exec <&-; echo closed; sleep 1000"),
                                  {.on_line = [](std::string_view) {}, .input = true});
    ASSERT_TRUE(process);
    ASSERT_TRUE(until([&] { return !process->write("text"); }));
    EXPECT_TRUE(process->running());
}

TEST_F(ProcessTest, GivesAnEmptyInputByDefault) {
    EXPECT_TRUE(run("cat").ok());
}

TEST_F(ProcessTest, StopsEverythingAProgramStarted) {
    // The first runs in the program's own group. The second left it, like many daemons do.
    const auto near = path("near"), far = path("far");
    auto process =
        commands.start(Command::shell("sh -c 'echo $$ >" + near +
                                      "; exec sleep 1000' | cat & setsid sh -c 'echo $$ >" + far +
                                      "; exec sleep 1000' & wait"),
                       {});
    ASSERT_TRUE(process);
    const auto near_pid = pid_from(near), far_pid = pid_from(far);
    ASSERT_TRUE(alive(near_pid));
    ASSERT_TRUE(alive(far_pid));
    *process = Process();
    EXPECT_TRUE(until([&] { return !alive(near_pid) && !alive(far_pid); }));
    EXPECT_TRUE(until([&] { return !has_children(); }));
}

TEST_F(ProcessTest, ForcesWhatDoesNotEndWhenAsked) {
    const auto stubborn = path("stubborn"), child = path("child");
    std::optional<Exit> result;
    auto process = commands.start(
        Command::shell("trap '' TERM; echo $$ >" + stubborn +
                       "; setsid sh -c 'trap \"\" TERM; echo $$ >" + child +
                       "; while :; do sleep 1000; done' & while :; do sleep 1000; done"),
        {.on_exit = [&](Exit exit) { result = std::move(exit); }});
    ASSERT_TRUE(process);
    const auto child_pid = pid_from(child);
    static_cast<void>(pid_from(stubborn));
    const auto start = Loop::Clock::now();
    process->stop(150ms);
    ASSERT_TRUE(until([&] { return result.has_value(); }));
    EXPECT_GE(Loop::Clock::now() - start, 150ms);
    EXPECT_EQ(result->signal, SIGKILL);
    EXPECT_FALSE(result->timed_out);
    EXPECT_TRUE(until([&] { return !alive(child_pid) && !has_children(); }));
}

TEST_F(ProcessTest, GivesTheRestTimeToCleanUp) {
    // The shell ends at once when asked. What it started needs a moment.
    const auto child = path("child"), clean = path("clean");
    std::optional<Exit> result;
    auto process = commands.start(Command::shell("sh -c 'trap \"sleep 0.2; echo done >" + clean +
                                                 "; exit\" TERM; echo $$ >" + child +
                                                 "; while :; do sleep 0.05; done'; true"),
                                  {.on_exit = [&](Exit exit) { result = std::move(exit); }});
    ASSERT_TRUE(process);
    const auto child_pid = pid_from(child);
    process->stop(10s);
    ASSERT_TRUE(until([&] { return result.has_value(); }));
    EXPECT_TRUE(until([&] { return !alive(child_pid); }));
    EXPECT_EQ(text_of(clean), "done\n");
}

TEST_F(ProcessTest, LooksAfterBackgroundProgramsWhenItEndsByItself) {
    // One ends when asked, one only by force, and one has left the group.
    const auto polite = path("polite"), stubborn = path("stubborn"), far = path("far");
    const auto background = [](const std::string &file, const std::string &before) {
        return "sh -c '" + before + "echo $$ >" + file + "; while :; do sleep 0.05; done' & ";
    };
    std::optional<Exit> result;
    auto process = commands.start(
        Command::shell(
            background(polite, "setsid sh -c \"echo \\$\\$ >" + far + "; exec sleep 1000\" & ") +
            background(stubborn, "trap \"\" TERM; ") + "while [ ! -s " + polite + " ] || [ ! -s " +
            stubborn + " ] || [ ! -s " + far + " ]; do sleep 0.01; done; echo ok"),
        {.on_exit = [&](Exit exit) { result = std::move(exit); }, .collect = true});
    ASSERT_TRUE(process);
    ASSERT_TRUE(until([&] { return result.has_value(); }));
    EXPECT_TRUE(result->ok());
    EXPECT_EQ(result->output, "ok\n");
    EXPECT_FALSE(process->running());
    EXPECT_TRUE(process->left_others());
    EXPECT_FALSE(has_children());
    const std::array pids{pid_from(polite), pid_from(stubborn), pid_from(far)};
    EXPECT_TRUE(std::ranges::all_of(pids, alive));
    process->stop(300ms);
    EXPECT_TRUE(until([&] { return !alive(pids[0]) && !alive(pids[2]); }));
    EXPECT_TRUE(alive(pids[1]));
    EXPECT_TRUE(until([&] { return !alive(pids[1]); }));
    EXPECT_FALSE(process->left_others());
}

TEST_F(ProcessTest, StopsBackgroundProgramsWithTheHandle) {
    const auto file = path("pid");
    const auto line = "sh -c 'echo $$ >" + file + "; exec sleep 1000' & while [ ! -s " + file +
                      " ]; do sleep 0.01; done";
    static_cast<void>(run(line));
    const auto first = pid_from(file);
    EXPECT_TRUE(until([&] { return !alive(first); }));

    std::filesystem::remove(file);
    Process process;
    pid_t second = 0;
    {
        Commands own(*loop);
        process = std::move(*own.start(Command::shell(line), {}));
        second = pid_from(file);
        ASSERT_TRUE(until([&] { return process.left_others(); }));
        EXPECT_TRUE(alive(second));
        // This one has nothing left when its Commands are gone.
        auto short_one = std::move(*own.start(Command::shell("sleep 0.05 &"), {}));
        ASSERT_TRUE(until([&] { return short_one.left_others(); }));
        ASSERT_TRUE(until([&] { return !short_one.left_others(); }));
    }
    EXPECT_FALSE(alive(second));
    EXPECT_FALSE(process.left_others());
}

TEST_F(ProcessTest, CallbacksMayDestroyTheProcess) {
    int calls = 0;
    Process process;
    auto started = commands.start(Command::shell("echo a; echo b; echo c; sleep 1000"),
                                  {.on_line =
                                       [&](std::string_view) {
                                           ++calls;
                                           process = Process();
                                       },
                                   .on_exit = [&](const Exit &) { ++calls; }});
    ASSERT_TRUE(started);
    process = std::move(*started);
    ASSERT_TRUE(until([&] { return calls > 0; }));
    ASSERT_TRUE(until([&] { return !has_children(); }));
    EXPECT_EQ(calls, 1);

    started = commands.start(Command::shell("exit 1"), {.on_exit = [&](const Exit &) {
                                 ++calls;
                                 process = Process();
                             }});
    process = std::move(*started);
    ASSERT_TRUE(until([&] { return calls > 1; }));
    EXPECT_FALSE(process);
}

TEST_F(ProcessTest, StartsProgramsWithACleanEnvironment) {
    setenv("NOTIFY_SOCKET", "/private", 1);
    setenv("MINNOW_TEST_KEEP", "kept", 1);
    setenv("MINNOW_TEST_REMOVE", "removed", 1);
    const auto exit =
        run("echo \"[$NOTIFY_SOCKET][$MINNOW_TEST_KEEP][$MINNOW_TEST_REMOVE][$MINNOW_TEST_ADD]\";"
            "pwd",
            {},
            {.folder = folder,
             .environment = {{"MINNOW_TEST_REMOVE", std::nullopt}, {"MINNOW_TEST_ADD", "a=b"}}});
    EXPECT_EQ(exit.output,
              "[][kept][][a=b]\n" + std::filesystem::canonical(folder).string() + '\n');
}

TEST_F(ProcessTest, KeepsSignalsAndFilesToItself) {
    const int leaked = open("/dev/null", O_RDONLY);
    sigset_t blocked, before;
    sigemptyset(&blocked);
    sigaddset(&blocked, SIGTERM);
    sigprocmask(SIG_BLOCK, &blocked, &before);
    std::vector<std::string> lines;
    int ended = 0;
    const auto show = [&](std::vector<std::string> arguments) {
        auto process =
            commands.start({.arguments = std::move(arguments)},
                           {.on_line = [&](std::string_view line) { lines.emplace_back(line); },
                            .on_exit = [&](const Exit &exit) { ended += exit.ok(); }});
        EXPECT_TRUE(process);
        EXPECT_TRUE(until([&] { return !process->running(); }));
    };
    show({"grep", "-E", "^Sig(Blk|Ign)", "/proc/self/status"});
    show({"ls", "/proc/self/fd"});
    sigprocmask(SIG_SETMASK, &before, nullptr);
    close(leaked);
    EXPECT_EQ(ended, 2);
    ASSERT_GE(lines.size(), 2U);
    // The C library keeps signals 32 and 33 for itself and lets nobody change them.
    // They stay ignored if whoever started this test ignores them.
    constexpr std::string_view name = "SigIgn:\t";
    ASSERT_TRUE(lines[1].starts_with(name)) << lines[1];
    constexpr auto reserved = 3ULL << 31U;
    EXPECT_EQ(std::stoull(lines[1].substr(name.size()), nullptr, 16) & ~reserved, 0U) << lines[1];
    lines.erase(lines.begin() + 1);
    // The last one is the folder that ls itself has open.
    EXPECT_EQ(lines, (std::vector<std::string>{"SigBlk:\t0000000000000000", "0", "1", "2", "3"}));
}

TEST_F(ProcessTest, LaunchedProgramsSurvive) {
    const auto file = path("pid");
    {
        Commands other(*loop);
        ASSERT_TRUE(other.launch(Command::shell("echo $$ >" + file + "; exec sleep 1000")));
        static_cast<void>(pid_from(file));
    }
    const auto pid = pid_from(file);
    EXPECT_TRUE(alive(pid));
    EXPECT_EQ(getsid(pid), pid);
    EXPECT_EQ(std::filesystem::read_symlink("/proc/" + std::to_string(pid) + "/fd/2"), "/dev/null");
    kill(pid, SIGKILL);
    EXPECT_TRUE(until([&] { return !has_children(); })) << "it stays as a zombie";
}

TEST_F(ProcessTest, SomeProgramsStay) {
    const auto wait = "echo ready; echo problem >&2; read line; echo $line; exec sleep 1000";
    std::string lines;
    const Process::Options options{.on_line = [&](auto line) { lines += line; },
                                   .on_error_line = [&](auto line) { lines += line; },
                                   .on_exit = [&](const Exit &) { lines += "end"; },
                                   .input = true,
                                   .stays = true};
    pid_t dropped = 0, kept = 0;
    std::optional<Process> late;
    {
        Commands other(*loop);
        auto process = other.start(Command::shell(wait), options);
        ASSERT_TRUE(process);
        dropped = process->pid();
        ASSERT_TRUE(until([&] { return lines.size() == 12; }));
        ASSERT_TRUE(process->write("written\n"));
        ASSERT_TRUE(until([&] { return lines.ends_with("written"); }));
        *process = {};
        auto second = other.start(Command::shell("exec sleep 1000"), options);
        ASSERT_TRUE(second);
        kept = second->pid();
        late = std::move(*second);
    }
    late.reset();
    EXPECT_TRUE(alive(dropped));
    EXPECT_TRUE(alive(kept));
    EXPECT_FALSE(lines.ends_with("end"));
    kill(dropped, SIGKILL);
    kill(kept, SIGKILL);
    EXPECT_TRUE(until([] { return !has_children(); })); // no zombies
}

TEST_F(ProcessTest, ProgramsThatStayTellHowTheyEnd) {
    std::optional<Process> process;
    std::optional<Exit> result;
    auto started = commands.start(Command::shell("exit 3"), {.on_exit =
                                                                 [&](Exit exit) {
                                                                     result = std::move(exit);
                                                                     process.reset();
                                                                 },
                                                             .stays = true});
    ASSERT_TRUE(started);
    process = std::move(*started);
    ASSERT_TRUE(until([&] { return result.has_value(); }));
    EXPECT_EQ(result->code, 3);
    EXPECT_FALSE(has_children());
}

TEST_F(ProcessTest, LaunchedProgramsLeaveNoZombies) {
    ASSERT_TRUE(commands.launch(Command::shell("exit 0")));
    ASSERT_TRUE(commands.launch(Command::shell("exit 1")));
    EXPECT_TRUE(until([&] { return !has_children(); }));
    EXPECT_FALSE(commands.launch({.arguments = {"no-such-program"}}));
}

TEST_F(ProcessTest, StopsWhatIsLeftAtTheEnd) {
    const auto polite = path("polite"), stubborn = path("stubborn");
    pid_t polite_pid, stubborn_pid;
    Process process, other;
    const auto start = [&](Commands &from, const std::string &line) {
        return std::move(*from.start(Command::shell(line), {}));
    };
    {
        Commands own(*loop);
        process = start(own, "echo $$ >" + polite + "; exec sleep 1000");
        other = start(own, "trap '' TERM; echo $$ >" + stubborn + "; while :; do sleep 1; done");
        polite_pid = pid_from(polite);
        stubborn_pid = pid_from(stubborn);
    }
    EXPECT_FALSE(alive(polite_pid));
    EXPECT_FALSE(alive(stubborn_pid));
    EXPECT_FALSE(has_children());
    EXPECT_FALSE(process.running());
    EXPECT_FALSE(process.write("text"));
}

TEST_F(ProcessTest, ManyShortPrograms) {
    int ended = 0;
    std::vector<Process> processes;
    for (int i = 0; i < 100; ++i) {
        auto process = commands.start({.arguments = {"true"}},
                                      {.on_exit = [&](const Exit &exit) { ended += exit.ok(); }});
        ASSERT_TRUE(process) << process.error().message;
        processes.push_back(std::move(*process));
    }
    ASSERT_TRUE(until([&] { return ended == 100; }));
    EXPECT_FALSE(has_children());
}

TEST_F(ProcessTest, ReportsMissingFileDescriptors) {
    rlimit before{};
    getrlimit(RLIMIT_NOFILE, &before);
    rlimit low = before;
    low.rlim_cur = static_cast<rlim_t>(dup(0));
    setrlimit(RLIMIT_NOFILE, &low);
    const auto process = commands.start(Command::shell("true"), {.collect = true});
    const auto launched = commands.launch(Command::shell("true"));
    setrlimit(RLIMIT_NOFILE, &before);
    close(static_cast<int>(low.rlim_cur));
    ASSERT_FALSE(process);
    EXPECT_EQ(process.error().message, "Could not create a pipe: Too many open files");
    EXPECT_FALSE(launched);
    EXPECT_FALSE(has_children());
}

} // namespace
} // namespace minnow
