#include "fixture.hpp"

#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <future>
#include <pthread.h>
#include <sys/wait.h>
#include <thread>

#include "base/errand.hpp"
#include "support/drives.hpp"
#include "support/slow_folder.hpp"

namespace minnow::script {
namespace {

using EngineTest = ScriptTest;

TEST_F(EngineTest, RunsLua) {
    EXPECT_TRUE(run("print('hello', 1, 1.5, nil, true)")) << all_problems();
    EXPECT_EQ(printed, "hello\t1\t1.5\tnil\ttrue\n");
    EXPECT_EQ(all_problems(), "");
}

TEST_F(EngineTest, SaysWhereAnErrorIs) {
    const auto found = problem("local function show(window)\n"
                               "  return window.title\n"
                               "end\n"
                               "local x = 1\n"
                               "x = show(nil) .. ''\n");
    EXPECT_EQ(found.file, "config.lua");
    EXPECT_EQ(found.line, 2);
    EXPECT_EQ(found.message, "attempt to index a nil value (local 'window')");
    EXPECT_EQ(found.text(), "config.lua:2: error: attempt to index a nil value (local 'window')\n"
                            "    at config.lua:2 in function 'show'\n"
                            "    at config.lua:5");
}

TEST_F(EngineTest, SaysWhereASyntaxErrorIs) {
    const auto found = problem("local a = {\n  1\n\nlocal b = 2\n");
    EXPECT_EQ(found.line, 4);
    EXPECT_EQ(found.message, "'}' expected (to close '{' at line 1) near 'local'");
}

TEST_F(EngineTest, FindsMisspelledNames) {
    const auto found = problem("local width = 5\n"
                               "-- widht\n"
                               "print('widht',\n"
                               "  widht)\n");
    EXPECT_EQ(found.message, "'widht' is not declared. Did you mean 'width'?");
    EXPECT_EQ(found.suggestion, "width");
    EXPECT_EQ(found.line, 4);
    EXPECT_EQ(found.column, 3);
    EXPECT_EQ(message("prnt(1)"), "'prnt' is not declared. Did you mean 'print'?");
    EXPECT_EQ(message("local x = tostrng(1)"),
              "'tostrng' is not declared. Did you mean 'tostring'?");
}

TEST_F(EngineTest, FindsNamesInFunctionsThatDoNotRun) {
    EXPECT_FALSE(run("local function never() return undefined_thing end"));
    ASSERT_EQ(problems.size(), 1U);
    EXPECT_EQ(problems[0].message, "'undefined_thing' is not declared.");
}

TEST_F(EngineTest, FindsAllWrongNamesAtOnce) {
    EXPECT_FALSE(run("print(first_thing)\nprint(second_thing)\nprint(first_thing)"));
    ASSERT_EQ(problems.size(), 2U);
    EXPECT_EQ(problems[0].line, 1);
    EXPECT_EQ(problems[1].line, 2);
}

TEST_F(EngineTest, ExplainsMissingDeclarations) {
    EXPECT_EQ(message("counter = 1"),
              "'counter' is not declared. Write 'local counter = ...' to make a new variable.");
    EXPECT_EQ(message("function helper() end"),
              "'helper' is not declared. Write 'local function helper'.");
    EXPECT_EQ(message("local x = lamp.percent"),
              "'lamp' is not declared. Add this at the top: local lamp = require(\"minnow.lamp\")");
    EXPECT_EQ(message("print = 5"), "'print' belongs to Lua and cannot be changed. Pick another "
                                    "name and declare it with local");
}

TEST_F(EngineTest, SaysWhatToUseInstead) {
    EXPECT_EQ(message("os.exit()"),
              "os.exit is not available. To stop Minnow, call quit() from require(\"minnow\").");
    EXPECT_EQ(message("io.popen('ls')"),
              "io.popen is not available. To read what a program prints, "
              "use run from require(\"minnow.process\").");
    EXPECT_EQ(message("os.execute('ls')"),
              "os.execute is not available. To run a program, use run or launch from "
              "require(\"minnow.process\").");
    EXPECT_EQ(message("dofile('x.lua')"),
              "'dofile' is not declared. Use require. It finds files in the config folder.");
    EXPECT_EQ(message("return ('x'):uper()"), "there is no 'string.uper'. Did you mean 'upper'?");
}

TEST_F(EngineTest, LoadsNoCompiledCode) {
    EXPECT_TRUE(run("print(load('return 1 + 1')())\n"
                    "print(load('\\27Lua', 'x', 'b'))\n"
                    "print(load(function() return nil end))"));
    EXPECT_TRUE(printed.starts_with("2\nnil\t"));
    EXPECT_NE(printed.find("attempt to load a binary chunk"), std::string::npos);
    EXPECT_FALSE(run("\x1bLua"));
    EXPECT_NE(message("setmetatable({}, { __gc = function() end })").find("__gc"),
              std::string::npos);
}

TEST_F(EngineTest, KeepsFinalizersOutOfReach) {
    EXPECT_TRUE(run("print(getmetatable(io.open('/etc/passwd')))\n"
                    "print(getmetatable(require('minnow.time')))\n"
                    "print(getmetatable('').__index == string, getmetatable({}))\n"
                    "local own = {} print(getmetatable(setmetatable({}, own)) == own)"));
    EXPECT_EQ(printed, "false\nfalse\ntrue\tnil\ntrue\n");
    EXPECT_EQ(message("getmetatable()"), "bad argument #1 to 'getmetatable' (value expected)");
}

TEST_F(EngineTest, CallsHandlersOfXpcall) {
    EXPECT_TRUE(run("print(xpcall(function(...) return 1, ... end, print, 2, nil))\n"
                    "print(xpcall(error, function(m) return 'got ' .. m end, 'x'))\n"
                    "local c = coroutine.wrap(function()\n"
                    "    return xpcall(function() coroutine.yield(1) error('y') end,\n"
                    "                  function() return 'handled' end)\n"
                    "end)\n"
                    "print(c()) print(c())"));
    EXPECT_EQ(printed, "true\t1\t2\tnil\nfalse\tgot x\n1\nfalse\thandled\n");
    EXPECT_EQ(message("xpcall(print)"),
              "bad argument #2 to 'xpcall' (function expected, got no value)");
}

TEST_F(EngineTest, StopsEndlessLoops) {
    const auto begin = std::clock();
    const auto found = problem("local x = 0\nwhile true do x = x + 1 end");
    const auto seconds = static_cast<double>(std::clock() - begin) / CLOCKS_PER_SEC;
    EXPECT_EQ(found.line, 2);
    EXPECT_EQ(found.message, "this ran for more than 0.5 seconds, so Minnow stopped it. Look for a "
                             "loop that never ends");
    EXPECT_GT(seconds, 0.45);
    // Lua still works.
    problems.clear();
    EXPECT_TRUE(run("local x = 0 for i = 1, 1000 do x = x + i end print(x)"));
    EXPECT_EQ(all_problems(), "");
}

TEST_F(EngineTest, StopsLoopsThatHide) {
    const std::string hang =
        "local hang = setmetatable({}, { __close = function() while true do end end })\n";
    const std::vector<std::string> hiding{
        "while true do pcall(function() while true do end end) end",
        "coroutine.wrap(function() while true do end end)()",
        "local c = coroutine.create(function() while true do end end)\n"
        "while true do coroutine.resume(c) end",
        "local c = coroutine.wrap(function() while true do coroutine.yield() end end)\n"
        "while true do c() end",
        "string.find(string.rep('a', 5000), string.rep('a-', 60) .. 'b')",
        "table.sort({ 3, 2, 1, 5, 4 }, function() while true do end end)",
        "local t = setmetatable({}, { __index = function() while true do end end })\n"
        "return t.x",
        // Lua calls these without hooks.
        "xpcall(function() while true do end end, function() while true do end end)",
        "xpcall(table.move, function() while true do end end, {}, 1, math.maxinteger - 1, 2)",
        // Functions of coroutines that run when these are closed.
        hang +
            "local c = coroutine.create(function() local x <close> = hang coroutine.yield() end)\n"
            "coroutine.resume(c) coroutine.close(c)",
        hang + "coroutine.wrap(function() local x <close> = hang error('stop') end)()",
        hang + "coroutine.wrap(function() local x <close> = hang while true do end end)()",
        hang +
            "local c = coroutine.create(function() local x <close> = hang while true do end end)\n"
            "coroutine.resume(c) coroutine.close(c)",
        hang + "coroutine.wrap(function() local x <close> = hang coroutine.close() end)()",
    };
    for (const auto &text : hiding) {
        restart({.time_limit = std::chrono::milliseconds(50)});
        const auto found = message(text);
        EXPECT_TRUE(found.find("so Minnow stopped it") != std::string::npos ||
                    found.find("took too long") != std::string::npos)
            << text << "\n"
            << found;
    }
}

// Loops of the standard library that run as often as their arguments say.
TEST_F(EngineTest, StopsEndlessLibraryCalls) {
    const std::string endless =
        "local endless = setmetatable({}, { __len = function() return math.maxinteger - 1 end })\n";
    const std::string words = "local words = setmetatable({}, { __index = type,\n"
                              "    __len = function() return 2147483000 end })\n";
    const std::string long_text = "local long = string.rep('a', 10000000)\n";
    const std::vector<std::string> calls{
        "table.move({}, 1, math.maxinteger - 1, 2)",
        "table.move({}, 1, math.maxinteger - 1, 1, {})",
        endless + "table.insert(endless, 1, 'x')",
        endless + "table.remove(endless, 1)",
        words + "table.sort(words)",
        words + "table.sort(words, rawequal)",
        "table.concat(setmetatable({}, { __index = function() return '' end }), '', 1, 1 << 60)",
        long_text + "long:find(long:sub(1, 5000000) .. 'b', 1, true)",
        long_text + "long:find('[' .. string.rep('b', 10000000) .. 'a]*')",
        long_text + "long:gsub('.-b', '')",
        long_text + "local list = table.move({ long }, 1, 1, 1)\n"
                    "for i = 1, 100000 do list[i] = long end\n"
                    "string.format(string.rep('%.1s', 100000), table.unpack(list))",
        "load(math.random)",
        "load(function() return ' ' end)",
        "local parts = {}\n"
        "for i = 1, 30000 do parts[i] = '::a' .. i .. '::x=1 ' end\n"
        "local labels = 'do ' .. table.concat(parts) .. ' end '\n"
        "load(labels:rep(40))",
        "os.date(string.rep('%c', 2000000), 0)",
    };
    for (const auto &text : calls) {
        restart({.time_limit = std::chrono::milliseconds(50)});
        const auto begin = std::clock();
        const auto found = message(text);
        EXPECT_TRUE(found.find("so Minnow stopped it") != std::string::npos ||
                    found.find("took too long") != std::string::npos)
            << text << "\n"
            << found;
        EXPECT_LT(std::clock() - begin, 2 * CLOCKS_PER_SEC) << text;
    }
}

TEST_F(EngineTest, ManyShortCallsAreNotStopped) {
    restart({.time_limit = std::chrono::milliseconds(20)});
    ASSERT_TRUE(run("local minnow = require('minnow')\n"
                    "minnow.command('work', function() for i = 1, 1000 do end end)"));
    const auto begin = std::clock();
    while (std::clock() - begin < CLOCKS_PER_SEC / 5) {
        ASSERT_TRUE(engine->run_command("work", {}));
    }
}

TEST_F(EngineTest, LimitsMemory) {
    restart({.memory_limit = std::size_t{8} << 20});
    EXPECT_EQ(message("local t = {} for i = 1, 1e9 do t[i] = {} end"),
              "this needs more than 8 MiB of memory. Look for a table or text that keeps growing");
    EXPECT_EQ(message("return ('x'):rep(1e10)"),
              "this needs more than 8 MiB of memory. Look for a table or text that keeps growing");
    problems.clear();
    EXPECT_TRUE(run("print('fine')"));
    EXPECT_LT(engine->memory(), std::size_t{8} << 20);
}

TEST_F(EngineTest, LimitsRecursion) {
    const auto found = problem("local function f(n) return 1 + f(n + 1) end\nf(1)");
    EXPECT_EQ(found.message, "this function keeps calling itself without an end (stack overflow)");
    EXPECT_EQ(found.line, 1);
    EXPECT_LT(found.trace.size(), 20U);
    EXPECT_NE(message("local t = {} t = setmetatable(t, { __index = function(_, k) return t[k] end "
                      "}) return t.x"),
              "");
    EXPECT_NE(message("return load('return ' .. ('('):rep(1000))()"), "");
}

// Runs work on a thread with a C stack of the given size.
void on_stack(std::size_t size, const std::function<void()> &work) {
    pthread_attr_t attributes;
    pthread_attr_init(&attributes);
    pthread_attr_setstacksize(&attributes, size);
    pthread_t thread{};
    const int started = pthread_create(
        &thread, &attributes,
        [](void *work) -> void * {
            (*static_cast<const std::function<void()> *>(work))();
            return nullptr;
        },
        const_cast<std::function<void()> *>(&work));
    pthread_attr_destroy(&attributes);
    ASSERT_EQ(started, 0);
    pthread_join(thread, nullptr);
}

// Each of these calls itself through C until Lua stops it. Running out of the C
// stack instead would end the shell, also with a smaller stack than usual or
// the larger frames of a build with sanitizers. The limits must stop them, not
// the timer, which a build with sanitizers on a busy computer can reach first.
TEST_F(EngineTest, EndsDeepCallsThroughC) {
    restart({.time_limit = std::chrono::minutes(1)});
    const std::string self = "local t; t = setmetatable({}, { ";
    const std::string pair =
        "local mt = {} local a, b = setmetatable({}, mt), setmetatable({}, mt)\n";
    const auto deep = [&] {
        for (const std::string &text : std::initializer_list<std::string>{
                 self + "__index = function(_, k) return t[k] end }) return t.x",
                 self + "__newindex = function(_, k, v) t[k] = v end }) t.x = 1",
                 self + "__call = function(self) local r = self() return r end }) t()",
                 self + "__tostring = function(self) return tostring(self) end }) print(t)",
                 self + "__len = function(self) return #self end }) return #t",
                 self + "__add = function(a, b) return a + b end }) return t + 1",
                 self + "__concat = function(a, b) return a .. b end }) return t .. 'x'",
                 self + "__close = function() local x <close> = t end }) local x <close> = t",
                 pair + "mt.__eq = function(a, b) return a == b end return a == b",
                 pair + "mt.__lt = function(a, b) return a < b end return a < b",
                 "local function f(s) return (s:gsub('.', f)) end return f('x')",
                 "local function f() table.sort({3, 2, 1}, function(a, b) f() return a < b end) "
                 "end f()",
                 "local function f() return select(2, pcall(f)) end error(f())",
                 "local function f() local ok, e = xpcall(f, tostring) assert(ok, e) end f()",
                 "local function f() coroutine.wrap(f)() end f()",
                 "local function f() assert(coroutine.resume(coroutine.create(f))) end f()",
                 "return load('return ' .. ('('):rep(100000) .. '1' .. (')'):rep(100000))()"}) {
            const auto found = message(text);
            EXPECT_FALSE(found.starts_with("this ran for")) << text;
            EXPECT_TRUE(run("print('still fine')")) << all_problems();
        }
        EXPECT_TRUE(run("local t = {} for i = 1, 2e5 do t = { t } end print(t, tostring(t))"));
        const std::string nested = "local t = {} for i = 1, 2e5 do t = { t } end\n";
        EXPECT_EQ(message(nested + "require('minnow').state(t)"), "tables are nested too deeply");
        EXPECT_EQ(message(nested + "require('minnow').state({}).x = t"),
                  "tables are nested too deeply");
        EXPECT_TRUE(run(nested + "require('minnow').state({ { { { { { t = {} } } } } } })"));
    };
    deep();
    on_stack(std::size_t{1} << 20, deep);
}

TEST_F(EngineTest, ErrorValuesCanBeAnything) {
    EXPECT_EQ(message("error('plain', 0)"), "plain");
    EXPECT_EQ(problem("error('plain', 0)").line, 1);
    EXPECT_TRUE(message("error({})").starts_with("table: "));
    EXPECT_EQ(message("error()"), "nil");
    EXPECT_EQ(message("error(setmetatable({}, { __tostring = function() return 'mine' end }))"),
              "mine");
}

class FolderTest : public ScriptTest {
  protected:
    void SetUp() override {
        ScriptTest::SetUp();
        std::string pattern = std::filesystem::temp_directory_path() / "minnow-script-XXXXXX";
        folder = mkdtemp(pattern.data());
        restart({.folder = folder});
    }
    void TearDown() override {
        std::filesystem::remove_all(folder);
        ScriptTest::TearDown();
    }
    void write(const std::string &name, std::string_view text) const {
        const auto path = std::filesystem::path(folder) / name;
        std::filesystem::create_directories(path.parent_path());
        std::ofstream(path) << text;
    }
    std::string folder;
};

TEST_F(FolderTest, RequiresFilesOnce) {
    write("config.lua", "local bar = require('bar')\n"
                        "print(bar.name, require('bar') == bar, require('widgets.clock'), "
                        "require('theme'))");
    write("bar.lua", "print('loading')\nreturn { name = 'main' }");
    write("widgets/clock.lua", "return 'clock'");
    write("theme/init.lua", "local x = 1");
    EXPECT_TRUE(engine->run_file("config.lua")) << all_problems();
    EXPECT_EQ(printed, "loading\nmain\ttrue\tclock\ttrue\n");
}

TEST_F(FolderTest, ExplainsWhatIsMissing) {
    EXPECT_FALSE(engine->run_file("config.lua"));
    ASSERT_EQ(problems.size(), 1U);
    EXPECT_EQ(problems[0].message, "Could not read config.lua: No such file or directory");
    EXPECT_EQ(message("require('bar')"), "there is no file bar.lua in the config folder");
    EXPECT_EQ(message("require('lamp')"), "there is no file lamp.lua in the config folder. Did you "
                                          "mean require(\"minnow.lamp\")?");
    EXPECT_EQ(message("require('minnow.lmap')"),
              "there is no module 'minnow.lmap'. Did you mean 'minnow.lamp'?");
    for (const auto *name : {"../secret", "/etc/passwd", "", "a..b", "."}) {
        EXPECT_NE(message("require('" + std::string(name) + "')").find("is not a name"),
                  std::string::npos);
    }
}

TEST_F(FolderTest, OnlyReadsPlainFiles) {
    // Reading a pipe would wait for someone to write into it.
    ASSERT_EQ(mkfifo((folder + "/pipe.lua").c_str(), 0600), 0);
    EXPECT_FALSE(engine->run_file("pipe.lua"));
    std::filesystem::create_directory(folder + "/folder.lua");
    EXPECT_FALSE(engine->run_file("folder.lua"));
    write("large.lua", std::string((std::size_t{4} << 20) + 1, ' '));
    EXPECT_FALSE(engine->run_file("large.lua"));
    ASSERT_EQ(problems.size(), 3U) << all_problems();
    EXPECT_EQ(problems[0].message, "Could not read pipe.lua: it is not a file");
    EXPECT_EQ(problems[1].message, "Could not read folder.lua: it is not a file");
    EXPECT_EQ(problems[2].message, "Could not read large.lua: it is larger than 4 MiB");
}

TEST_F(FolderTest, ReportsMistakesInOtherFiles) {
    write("bar.lua", "local x = 1\nreturn undefined_name");
    EXPECT_FALSE(run("require('bar')"));
    ASSERT_EQ(problems.size(), 1U) << all_problems();
    EXPECT_EQ(problems[0].text(), "bar.lua:2:8: error: 'undefined_name' is not declared.");
    problems.clear();

    write("other.lua", "local function f() local t = nil; return t.x end\nreturn (f())");
    EXPECT_FALSE(run("local a = 1\nrequire('other')"));
    ASSERT_EQ(problems.size(), 1U) << all_problems();
    EXPECT_EQ(problems[0].text(),
              "other.lua:1: error: attempt to index a nil value (local 't')\n"
              "    at other.lua:1 in function 'f'\n    at other.lua:2\n    at config.lua:2");
    problems.clear();

    write("broken.lua", "local = 5");
    EXPECT_EQ(problem("require('broken')").file, "broken.lua");
}

TEST_F(FolderTest, FilesThatRequireEachOther) {
    write("a.lua", "return require('b')");
    write("b.lua", "return require('a')");
    EXPECT_NE(message("require('a')").find("two files require each other"), std::string::npos);
}

TEST_F(FolderTest, OpensOnlyRegularFiles) {
    write("data.txt", "one\ntwo\n");
    EXPECT_TRUE(run("for line in io.lines('" + folder + "/data.txt') do print(line) end\n" +
                    "print(io.open('/dev/zero'))\n" +
                    "local f = io.open('/proc/self/stat') print(f ~= nil) f:close()"))
        << all_problems();
    EXPECT_EQ(printed, "one\ntwo\nnil\t/dev/zero: it is not a regular file\t22\ntrue\n");
}

TEST_F(FolderTest, RemovesAndRenamesFiles) {
    write("a", "text");
    EXPECT_TRUE(run("local folder = '" + folder +
                    "/'\n"
                    "print(os.rename(folder .. 'a', folder .. 'b'))\n"
                    "print(os.rename(folder .. 'a', folder .. 'b'))\n"
                    "print(os.remove(folder .. 'b'))\n"
                    "print(select(3, os.remove(folder .. 'b')))\n"))
        << all_problems();
    EXPECT_EQ(printed, "true\nnil\tNo such file or directory\t2\ntrue\n2\n");
}

TEST_F(FolderTest, FilesOnDrivesThatDoNotAnswer) {
    minnow::testing::with_drives(folder, [&](minnow::testing::Drives &drives) {
        const auto names = "local live, dead = '" + drives.live + "', '" + drives.dead + "'\n";
        drive_patience = std::chrono::seconds(20);
        write("live/data.txt", "one\n");
        EXPECT_TRUE(run(names + "for line in io.lines(live .. '/data.txt') do print(line) end\n"
                                "print(io.open(live))\n"
                                "print(os.rename(live .. '/data.txt', live .. '/new'))\n"
                                "local f = io.open(live .. '/new') print(f:read()) f:close()\n"
                                "f = io.open(live .. '/other', 'w') f:write('x') f:close()\n"
                                "print(os.remove(live .. '/new'))\n"
                                "print(select(3, os.remove(live .. '/new')))\n"))
            << all_problems();
        EXPECT_EQ(printed, "one\nnil\t" + drives.live +
                               ": it is not a regular file\t22\ntrue\none\ntrue\n2\n");
        EXPECT_TRUE(std::filesystem::exists(drives.live + "/other"));

        printed.clear();
        drive_patience = std::chrono::milliseconds(100);
        std::filesystem::create_symlink(drives.dead + "/a", folder + "/link");
        EXPECT_TRUE(run(names +
                        "print(io.open(dead .. '/a'))\n"
                        "print(io.open(dead .. '/a', 'w'))\n"
                        "print(pcall(io.lines, dead .. '/a'))\n"
                        "print(os.remove(dead .. '/a'))\n"
                        "print(select('#', os.rename(live .. '/other', dead .. '/a')))\n"
                        "print(os.remove('" +
                        folder + "/link'))\n"))
            << all_problems();
        const auto silent = drives.dead + "/a: its drive does not answer";
        EXPECT_EQ(printed, "nil\t" + silent + "\t110\nnil\t" + silent + "\t110\nfalse\t" + silent +
                               "\nnil\t" + silent + "\t110\n3\ntrue\n");
    });
}

TEST_F(FolderTest, ChangesNoFileAfterItHasGivenUp) {
    minnow::testing::with_drives(folder, [&](minnow::testing::Drives &drives) {
        write("a", "old");
        std::filesystem::create_directory(folder + "/real");
        write("real/a", "old");
        write("real/b", "old");
        {
            minnow::testing::SlowFolder drive(drives.connection.get(), folder + "/real");
            drive.hang();
            drive_patience = std::chrono::milliseconds(50);
            EXPECT_TRUE(run("local slow, live = '" + drives.dead + "/', '" + drives.live +
                            "/'\n"
                            "print(os.remove(slow .. 'a'))\n"
                            "print(os.rename(slow .. 'b', live .. 'b'))\n"))
                << all_problems();
            const auto silent = ": its drive does not answer\t110\n";
            EXPECT_EQ(printed, "nil\t" + drives.dead + "/a" + silent + "nil\t" + drives.dead +
                                   "/b" + silent);
            drive_patience = std::chrono::milliseconds(100);
            drive.go_on();
            // All processes end once the drive has answered them.
            while (minnow::Errand::ask(drives.live, [] { return ""; }) &&
                   waitpid(-1, nullptr, WNOHANG) == 0) {
                std::this_thread::sleep_for(std::chrono::milliseconds(5));
            }
        }
        drives.connection.reset();
        EXPECT_TRUE(std::filesystem::exists(folder + "/real/a"));
        EXPECT_TRUE(std::filesystem::exists(folder + "/real/b"));
    });
}

// The kernel may still know that there is no such file when its drive is gone.
TEST_F(FolderTest, MakesNoFileOnADriveThatDoesNotAnswer) {
    minnow::testing::with_drives(folder, [&](minnow::testing::Drives &drives) {
        std::filesystem::create_directory(folder + "/real");
        write("a", "old");
        std::filesystem::create_symlink(drives.dead + "/new", folder + "/link");
        {
            minnow::testing::SlowFolder drive(drives.connection.get(), folder + "/real");
            drive.remember_missing = true;
            for (const char *name : {"/new", "/other"}) {
                EXPECT_FALSE(std::filesystem::exists(drives.dead + name));
                ASSERT_EQ(reach(drives.dead + name), Reach::nothing);
            }
            drive.hang();
            drive_patience = std::chrono::milliseconds(50);
            // Otherwise this test would wait forever.
            std::promise<void> done;
            std::thread rescue([&, over = done.get_future()] {
                over.wait_for(std::chrono::seconds(10));
                drive.go_on();
            });
            const auto start = std::chrono::steady_clock::now();
            EXPECT_TRUE(run("local slow = '" + drives.dead + "/'\n" +
                            "print(io.open(slow .. 'new'))\n"
                            "print(io.open(slow .. 'new', 'w'))\n"
                            "print(os.rename('" +
                            folder +
                            "/a', slow .. 'other'))\n"
                            "print(select(3, io.open('" +
                            folder + "/link', 'w')))\n"))
                << all_problems();
            EXPECT_LT(std::chrono::steady_clock::now() - start, std::chrono::seconds(9));
            const auto silent = ": its drive does not answer\t110\n";
            EXPECT_EQ(printed, "nil\t" + drives.dead + "/new: No such file or directory\t2\nnil\t" +
                                   drives.dead + "/new" + silent + "nil\t" + drives.dead +
                                   "/other" + silent + "110\n");
            drive_patience = std::chrono::milliseconds(100);
            done.set_value();
            rescue.join();
        }
        drives.connection.reset();
        EXPECT_TRUE(std::filesystem::exists(folder + "/a"));
        EXPECT_TRUE(std::filesystem::is_empty(folder + "/real"));
    });
}

TEST_F(FolderTest, HostileFiles) {
    write("config.lua", std::string("\xEF\xBB\xBFprint('bom')"));
    EXPECT_TRUE(engine->run_file("config.lua")) << all_problems();
    EXPECT_EQ(printed, "bom\n");
    for (const auto &text :
         {std::string("\0\0\0", 3), std::string("\xff\xfe\x00x", 4), std::string(300000, '('),
          std::string("'"), std::string("--[["), "return " + std::string(5000, '#')}) {
        problems.clear();
        run(text);
        EXPECT_FALSE(problems.empty() && text != "--[[");
    }
    problems.clear();
    EXPECT_FALSE(engine->run_file("."));
    EXPECT_FALSE(problems.empty());
}

} // namespace
} // namespace minnow::script
