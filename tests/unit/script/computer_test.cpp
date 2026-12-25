#include "fixture.hpp"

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

    std::string home;
};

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
          "files.write { path = '~/b.txt/c', text = '', on_done = function(p) print('failed', p ~= "
          "nil) end }\n");
    expect("saved\tnil");
    EXPECT_EQ(get("new/c.txt"), "three");
    expect("failed\ttrue");
    EXPECT_EQ(message("require('minnow.files').read('a.txt')"),
              "A path has to begin with / or ~/, not 'a.txt'");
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
    EXPECT_TRUE(printed.starts_with("2\nwaiting\t0.5\n")) << printed;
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
