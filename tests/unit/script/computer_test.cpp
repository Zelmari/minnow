#include "base/files.hpp"
#include "fixture.hpp"
#include "script/types.hpp"
#include "service/apps_module.hpp"
#include "support/drives.hpp"

#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <gtest/gtest.h>
#include <iterator>

// The modules for programs, files, settings, apps and the state of the
// computer, used from Lua. What the services do is tested without Lua, so this
// is about the way in between.
namespace minnow::script {
namespace {

namespace fs = std::filesystem;
using namespace std::chrono_literals;

class ComputerTest : public ScriptTest {
  protected:
    void SetUp() override {
        std::string name = fs::temp_directory_path() / "minnow-home-XXXXXX";
        home = mkdtemp(name.data());
        for (const auto *variable : {"HOME", "XDG_RUNTIME_DIR", "PIPEWIRE_RUNTIME_DIR"}) {
            setenv(variable, home.c_str(), 1);
        }
        for (const auto *variable : {"XDG_STATE_HOME", "XDG_DATA_HOME"}) {
            unsetenv(variable);
        }
        setenv("XDG_DATA_DIRS", (home + "/share").c_str(), 1);
        setenv("DBUS_SYSTEM_BUS_ADDRESS", "unix:path=/does/not/exist", 1);
        ScriptTest::SetUp();
    }
    void TearDown() override {
        ScriptTest::TearDown();
        fs::remove_all(home);
    }

    void put(const std::string &file, const std::string &text) const {
        fs::create_directories(fs::path(home + "/" + file).parent_path());
        std::ofstream(home + "/" + file) << text;
    }
    std::string get(const std::string &file) const {
        std::ifstream stream(home + "/" + file);
        return {std::istreambuf_iterator<char>(stream), {}};
    }
    void start(const std::string &text) {
        ASSERT_TRUE(run("local minnow = require('minnow')\n" + text)) << all_problems();
    }
    void expect(const std::string &text) {
        wait_for([&] { return printed.contains(text) || !problems.empty(); });
        EXPECT_TRUE(printed.contains(text)) << printed << all_problems();
        printed.clear();
    }
    static bool alive(int pid) {
        // It can also end while this reads, which is an error then.
        const auto stat = read_file("/proc/" + std::to_string(pid) + "/stat");
        // Z has ended, and X is about to vanish.
        return stat && !stat->contains(") Z ") && !stat->contains(") X ");
    }

    std::string home;
};

TEST_F(ComputerTest, RunsPrograms) {
    start("local process = require('minnow.process')\n"
          "process.run { command = { 'sh', '-c', 'echo \"$1 $A\"; pwd; echo bad >&2; exit 3', 'x', "
          "'a  b' },\n"
          "  environment = { A = 5, HOME = false },\n"
          "  on_exit = function(r) print(r.ok, r.code, r.signal, r.timed_out, r.output, r.errors) "
          "end }\n");
    expect("false\t3\tnil\tfalse\ta  b 5\n" + home + "\n\tbad\n");

    start("local process = require('minnow.process')\n"
          "process.run { shell = 'echo one; echo two', on_line = function(l) print('[' .. l .. "
          "']') end,\n"
          "  on_exit = function(r) print(r.ok, r.output == '') end }\n");
    expect("[one]\n[two]\ntrue\ttrue\n");

    start("local process = require('minnow.process')\n"
          "process.run { command = 'cat', input = 'Hello', on_exit = function(r) print(r.output) "
          "end }\n"
          "process.run { command = { 'sleep', '100' }, time_limit = 0.05,\n"
          "  on_exit = function(r) print(r.timed_out, r.code, r.signal) end }\n");
    expect("Hello");
    expect("true\tnil\t15");
}

TEST_F(ComputerTest, LetsProgramsPrintALot) {
    start("local process = require('minnow.process')\n"
          "process.run { shell = 'head -c 5000000 /dev/zero; echo end >&2', on_exit = function(r)\n"
          "  print(r.ok, #r.output, r.too_much_output, r.errors) end }\n");
    expect("true\t4194304\ttrue\tend\n");
    start("local process = require('minnow.process')\n"
          "process.run { shell = 'head -c 5000000 /dev/zero', keep_output = false,\n"
          "  on_exit = function(r) print(r.ok, r.output == '', r.too_much_output) end }\n");
    expect("true\ttrue\tfalse");
}

TEST_F(ComputerTest, TalksToPrograms) {
    start("local process = require('minnow.process')\n"
          "local p p = process.run { command = 'cat', keep_input = true, on_line = print,\n"
          "  on_exit = function() print('ended', p.running) end }\n"
          "p:write('first\\n')\n"
          "minnow.command('more', function() p:write('second\\n') p:close_input() end)\n"
          "minnow.command('late', function() p:write('third\\n') end)\n"
          "minnow.command('stop', function() p:stop() end)\n");
    expect("first");
    ASSERT_TRUE(engine->run_command("more", {}));
    expect("second\nended\tfalse");
    EXPECT_FALSE(engine->run_command("late", {}));
    EXPECT_TRUE(engine->run_command("stop", {}));
}

TEST_F(ComputerTest, ForgivesProgramsThatIgnoreTheirInput) {
    start("local process = require('minnow.process')\n"
          "local started, ended = 0, 0\n"
          "local function start_some()\n"
          "  for _ = 1, 20 do\n"
          "    started = started + 1\n"
          "    process.run { command = 'true',\n"
          "      input = started % 2 == 0 and 'x' or string.rep('x', 200000),\n"
          "      on_exit = function(exit)\n"
          "        ended = ended + 1\n"
          "        if ended == 200 then print('all', exit.ok) elseif ended == started then "
          "start_some() end\n"
          "      end }\n"
          "  end\n"
          "end\n"
          "start_some()\n");
    expect("all\ttrue");
}

TEST_F(ComputerTest, StopsProgramsWithTheirConfig) {
    start("local process = require('minnow.process')\n"
          "process.run { shell = 'echo $$; sleep 1000 & echo $!; wait', on_line = print }\n"
          "process.launch { shell = 'echo $$ > stays; exec sleep 1000' }\n");
    wait_for(
        [&] { return std::ranges::count(printed, '\n') == 2 && get("stays").ends_with('\n'); });
    const int first = std::stoi(printed);
    const int second = std::stoi(printed.substr(printed.find('\n')));
    const int stays = std::stoi(get("stays"));
    EXPECT_TRUE(alive(first) && alive(second) && alive(stays));
    restart();
    wait_for([&] { return !alive(first) && !alive(second); });
    EXPECT_TRUE(alive(stays));
    kill(stays, SIGKILL);
}

TEST_F(ComputerTest, StopsWhatAShellLeftBehind) {
    start("local process = require('minnow.process')\n"
          "process.run { shell = 'sleep 1000 > /dev/null & echo $!', on_line = print,\n"
          "  on_exit = function() print('ended') end }\n");
    wait_for([&] { return printed.contains("ended"); });
    const int left = std::stoi(printed);
    engine->collect_garbage();
    loop->turn(std::chrono::milliseconds(1));
    EXPECT_TRUE(alive(left)) << "it stays as long as the config";
    restart();
    wait_for([&] { return !alive(left); });
}

TEST_F(ComputerTest, ForgetsProgramsThatEnded) {
    // Not only when the config is loaded again.
    start("local process = require('minnow.process')\n"
          "local weak = setmetatable({}, { __mode = 'k' })\n"
          "local p = process.run { command = 'true', on_exit = function() print('ended') end }\n"
          "weak[p] = true\n"
          "minnow.command('left', function()\n"
          "  local p = next(weak)\n"
          "  print('gone', p == nil or not p.exists)\n"
          "end)\n");
    expect("ended");
    engine->collect_garbage();
    loop->turn(std::chrono::milliseconds(1));
    ASSERT_TRUE(engine->run_command("left", {}));
    expect("gone\ttrue");
    EXPECT_TRUE(engine->scope().empty());
}

TEST_F(ComputerTest, ExplainsWhatIsWrongWithAProgram) {
    const std::string process = "require('minnow.process').";
    EXPECT_EQ(message(process + "run {}"),
              "Give a program either as 'command' or as a line for the 'shell'");
    EXPECT_EQ(message(process + "run { command = {}, on_line = print }"), "'command' is empty");
    EXPECT_EQ(message(process + "run { command = 'x', shell = 'y' }"),
              "Give a program either as 'command' or as a line for the 'shell'");
    EXPECT_TRUE(
        message(process + "run { command = '/does/not/exist' }").contains("/does/not/exist"));
    EXPECT_TRUE(
        message(process + "launch { command = '/does/not/exist' }").contains("/does/not/exist"));
    EXPECT_TRUE(message(process + "run { command = 'true', folder = 'x' }").contains("~/"));
    EXPECT_TRUE(
        message(process + "run { command = 'true', environment = { A = {} } }").contains("'A'"));
    EXPECT_TRUE(message(process + "run { cmd = 'true' }").contains("cmd"));
}

TEST_F(ComputerTest, FollowsFiles) {
    put("a.txt", "one");
    start(
        "local files = require('minnow.files')\n"
        "minnow.watch(function() print('text', files.read('~/a.txt'), files.read('~/b.txt')) end)\n"
        "minnow.watch(function() print('list', table.concat(files.list('~/dir'), ' ')) end)\n");
    expect("text\tone\tnil\nlist\t\n");
    put("b.txt", "two");
    expect("text\tone\ttwo");
    fs::remove(home + "/a.txt");
    expect("text\tnil\ttwo");
    put("dir/z", "");
    put("dir/.hidden", "");
    expect("list\tz");
    put("dir/a", "");
    expect("list\ta z");

    start("local files = require('minnow.files')\n"
          "files.write { path = '~/new/c.txt', text = 'three', on_done = function(p) "
          "print('saved', p) end }\n"
          "files.write { path = '~/b.txt/c', text = '', on_done = function(p) "
          "print('failed', p) end }\n"
          "files.write { path = '/proc/none', text = '', on_done = function(p, message) "
          "print('refused', p, #message > 5) end }\n");
    expect("saved\tnil");
    EXPECT_EQ(get("new/c.txt"), "three");
    expect("failed\twrong_path");
    expect("refused\twrong_path\ttrue");
    EXPECT_EQ(message("require('minnow.files').read('a.txt')"),
              "A path has to begin with / or ~/, not 'a.txt'");
}

TEST_F(ComputerTest, ReadsFilesAsTheyAreInHandlers) {
    put("x", "old");
    start("local files, process = require('minnow.files'), require('minnow.process')\n"
          "minnow.watch(function() return files.read('~/x') end, function() end)\n"
          "print('before', files.read('~/x'), #files.list('~/dir'))\n"
          "process.run { shell = 'printf new > ~/x; mkdir ~/dir; touch ~/dir/a',\n"
          "  on_exit = function()\n"
          "    print('after', files.read('~/x'), #files.list('~/dir'))\n"
          "    files.write { path = '~/x', text = 'newer', on_done = function()\n"
          "      print('written', files.read('~/x')) end }\n"
          "  end }\n");
    expect("before\told\t0\nafter\tnew\t1\nwritten\tnewer\n");

    // Nothing tells when files of the kernel change.
    start("local files = require('minnow.files')\n"
          "local first = files.read('/proc/uptime')\n"
          "local again\n"
          "again = minnow.every(0.1, function()\n"
          "  if files.read('/proc/uptime') ~= first then print('later') again:stop() end\n"
          "end)\n");
    expect("later");
    start("local files = require('minnow.files')\n"
          "local state, seen = minnow.state { on = true }, nil\n"
          "minnow.watch(function()\n"
          "  if not state.on then return end\n"
          "  local text = files.read('/proc/uptime')\n"
          "  print(text ~= seen and 'new' or 'old')\n"
          "  seen = text\n"
          "end)\n"
          "minnow.after(0.1, function() state.on = false end)\n"
          "minnow.after(0.2, function() state.on = true end)\n"
          "minnow.after(0.4, function() print('end') end)\n");
    expect("new\nnew\nend\n");
}

TEST_F(ComputerTest, NoDriveHoldsUpReadingFiles) {
    minnow::testing::with_drives(home, [&](minnow::testing::Drives &drives) {
        std::ofstream(drives.live + "/a") << "far";
        for (const auto patience : {20000ms, 0ms}) {
            drive_patience = patience;
            start("local files = require('minnow.files')\n"
                  "minnow.watch(function() print('text', files.read('~/live/a')) end)\n"
                  "minnow.watch(function() print('list', #files.list('~/live')) end)\n"
                  "minnow.after(0.1, function() print('end') end)\n");
            if (patience > 0ms) {
                // At once, and only once.
                EXPECT_EQ(printed, "text\tfar\nlist\t1\n");
                wait_for([&] { return printed.contains("end"); });
                EXPECT_EQ(printed, "text\tfar\nlist\t1\nend\n");
                printed.clear();
            } else {
                expect("text\tfar\n");
            }
            std::ofstream(drives.live + "/a") << "changed";
            expect("text\tchanged\n");
            std::ofstream(drives.live + "/a") << "far";
        }

        drive_patience = 50ms;
        start("local files = require('minnow.files')\n"
              "minnow.watch(function() print('dead', files.read('~/dead/a')) end)\n"
              "minnow.watch(function() print('names', #files.list('~/dead')) end)\n"
              "print('read', pcall(files.read, '~/dead/b'))\n"
              "print('list', pcall(files.list, '~/dead'))\n");
        // An empty answer could make a config write over the file.
        const std::string message = " does not answer\n";
        expect("dead\tnil\nnames\t0\nread\tfalse\tThe drive with " + drives.dead + "/b" + message +
               "list\tfalse\tThe drive with " + drives.dead + message);
        drive_patience = 100ms;
    });
}

TEST_F(ComputerTest, RemembersSettings) {
    put(".local/state/minnow/settings.json",
        R"({"theme": "dark", "size": 1.5, "deep": {"list": [1, "b", true, null]}, "huge": 18446744073709551615})");
    start(
        "local settings = require('minnow.settings')\n"
        "minnow.watch(function() print('theme', settings.get('theme', 'light')) end)\n"
        "local deep = settings.get('deep')\n"
        "print(settings.get('size'), deep.list[1], deep.list[2], deep.list[3], "
        "settings.get('huge'))\n"
        "print(settings.get('none'), settings.get('none', 5), table.concat(settings.names, ' '))\n"
        "minnow.command('set', function()\n"
        "  settings.set('theme', 'blue')\n"
        "  settings.set('table', { a = { 1, 2.5, 'x' }, b = false })\n"
        "end)\n"
        "minnow.command('remove', function() settings.remove('theme') end)\n");
    EXPECT_TRUE(printed.contains("theme\tdark\n")) << printed;
    EXPECT_TRUE(printed.contains("1.5\t1\tb\ttrue\t1.8446744073709552e+19\n")) << printed;
    EXPECT_TRUE(printed.contains("nil\t5\tdeep huge size theme\n")) << printed;
    printed.clear();
    ASSERT_TRUE(engine->run_command("set", {}));
    expect("theme\tblue");
    ASSERT_TRUE(engine->run_command("remove", {}));
    expect("theme\tlight");
    wait_for([&] {
        const auto text = get(".local/state/minnow/settings.json");
        return text.contains("table") && !text.contains("theme");
    });

    // Another start.
    engine.reset();
    modules.reset();
    modules = std::make_unique<Modules>(*loop, test_modules());
    restart();
    start("local t = require('minnow.settings').get('table')\n"
          "print(t.a[1], t.a[2], t.a[3], t.b)\n");
    EXPECT_EQ(printed, "1\t2.5\tx\tfalse\n");
}

TEST_F(ComputerTest, FindsAndStartsApps) {
    put("share/applications/fox.desktop",
        "[Desktop Entry]\nType=Application\nName=Firefox\nGenericName=Web Browser\nIcon=fox\n"
        "Exec=sh -c \"echo \\\\$1 > '" +
            home +
            "/started'\" x %u\n"
            "Actions=new;\n[Desktop Action new]\nName=New Window\nExec=sh -c \"echo new > '" +
            home + "/started'\"\n");
    put("share/applications/cat.desktop", "[Desktop Entry]\nType=Application\nName=Cat\n");
    start("local apps = require('minnow.apps')\n"
          "for _, a in ipairs(apps.all) do print(a.id, a.name, a.description, a.icon, #a.actions) "
          "end\n"
          "print(#apps.search(''), #apps.search('', 1), apps.search('brow')[1].name)\n"
          "print(apps.find('fox').actions[1].name, apps.find('dog'))\n"
          "minnow.command('open', function() apps.launch { id = 'fox', open = 'https://x.org' } "
          "end)\n"
          "minnow.command('new', function() apps.launch { id = 'fox', action = 'new' } end)\n");
    EXPECT_EQ(printed, "cat.desktop\tCat\t\t\t0\nfox.desktop\tFirefox\tWeb Browser\tfox\t1\n"
                       "2\t1\tFirefox\nNew Window\tnil\n");
    ASSERT_TRUE(engine->run_command("open", {})) << all_problems();
    wait_for([&] { return get("started") == "https://x.org\n"; });
    ASSERT_TRUE(engine->run_command("new", {})) << all_problems();
    wait_for([&] { return get("started") == "new\n"; });
    EXPECT_EQ(message("require('minnow.apps').launch { id = 'dog' }"),
              "There is no app called dog");
}

TEST_F(ComputerTest, LetsAppsComeToTheFront) {
    engine.reset();
    modules->provide(Apps_type, [this] {
        auto apps = api::Apps::create(*loop);
        static_cast<AppsModule &>(*apps).activation_token = [count = 0]() mutable {
            return ++count == 1 ? "token-1" : "";
        };
        return apps;
    });
    restart();
    put("share/applications/fox.desktop",
        "[Desktop Entry]\nType=Application\nName=Fox\nExec=sh -c \"echo "
        "[\\$XDG_ACTIVATION_TOKEN] >> '" +
            home + "/started'\"\n");
    start("local apps = require('minnow.apps')\n"
          "minnow.command('open', function() apps.launch { id = 'fox' } end)\n");
    ASSERT_TRUE(engine->run_command("open", {})) << all_problems();
    wait_for([&] { return get("started") == "[token-1]\n"; });
    ASSERT_TRUE(engine->run_command("open", {})) << all_problems();
    wait_for([&] { return get("started") == "[token-1]\n[]\n"; });
}

TEST_F(ComputerTest, MeasuresTheComputer) {
    start("local system = require('minnow.system')\n"
          "print(system.interval)\n"
          "system.interval = 0.5\n"
          "minnow.watch(function()\n"
          "  local all = system.cpu_percent and #system.cpu_cores > 0 and system.download\n"
          "    and system.upload and #system.interfaces >= 0\n"
          "  print(all and 'ready' or 'waiting', system.interval)\n"
          "end)\n"
          "print(system.memory_total > system.memory_used, system.memory_percent <= 100,\n"
          "  system.swap_used <= system.swap_total, system.swap_percent <= 100, #system.load,\n"
          "  system.uptime > 0)\n"
          "for _, disk in ipairs(system.disks) do assert(disk.total >= disk.used) end\n"
          "for _, sensor in ipairs(system.sensors) do assert(sensor.temperature < 200) end\n"
          "local _ = system.cpu_temperature, system.gpu_percent\n");
    EXPECT_TRUE(printed.starts_with("0\nwaiting\t0.5\n")) << printed;
    EXPECT_TRUE(printed.contains("true\ttrue\ttrue\ttrue\t3\ttrue\n")) << printed;
    expect("ready\t0.5");
}

TEST_F(ComputerTest, CopesWithoutSound) {
    start(
        "local audio = require('minnow.audio')\n"
        "print(audio.available, audio.output.percent, audio.output.name == '', audio.input.muted,\n"
        "  #audio.outputs, #audio.inputs, #audio.playing, #audio.recording)\n");
    EXPECT_EQ(printed, "false\tnil\ttrue\tfalse\t0\t0\t0\t0\n");
}

// This computer may have such lights. They are only read.
TEST_F(ComputerTest, ReadsTheBrightness) {
    start("local brightness = require('minnow.brightness')\n"
          "print(brightness.available == (brightness.percent ~= nil))\n"
          "print((brightness.keyboard_percent or 0) >= 0)\n");
    EXPECT_EQ(printed, "true\ntrue\n");
}

} // namespace
} // namespace minnow::script
