#include "fixture.hpp"

#include "api/lamp.hpp"

namespace minnow::script {
namespace {

using BindingTest = ScriptTest;

const std::string lamp = "local minnow = require('minnow')\n"
                         "local lamp = require('minnow.lamp')\n";

TEST_F(BindingTest, ReadsFieldsWhenTheyChange) {
    ASSERT_TRUE(run(lamp + "minnow.watch(function()\n"
                           "  print(lamp.available, lamp.percent, lamp.color)\n"
                           "end)"))
        << all_problems();
    EXPECT_EQ(printed, "false\tnil\twarm\n");
    wait_for([&] { return printed.ends_with("true\t80\twarm\n"); });
    printed.clear();
    ASSERT_TRUE(run(lamp + "lamp.percent = 50"));
    EXPECT_EQ(printed, "true\t50\twarm\n");
    printed.clear();
    ASSERT_TRUE(run(lamp + "lamp.percent = 50"));
    EXPECT_EQ(printed, "");
}

TEST_F(BindingTest, StartsNothingUntilItIsRead) {
    ASSERT_TRUE(run(lamp + "local blink = lamp.blink"));
    EXPECT_TRUE(engine->state());
    EXPECT_EQ(Reactor::edges(), 0U);
}

TEST_F(BindingTest, ChecksEveryName) {
    auto found = problem(lamp + "print(lamp.percnt)");
    EXPECT_EQ(found.message, "lamp has no 'percnt'. Did you mean 'percent'?");
    EXPECT_EQ(found.line, 3);
    EXPECT_EQ(found.column, 12);
    EXPECT_EQ(found.suggestion, "percent");
    EXPECT_EQ(message(lamp + "print(lamp.brightness)"),
              "lamp has no 'brightness'. Did you mean 'percent'?");
    EXPECT_EQ(message(lamp + "lamp.colour = 1"), "lamp has no 'colour'. Did you mean 'color'?");
    EXPECT_EQ(message(lamp + "print(lamp.zzzzzz)"), "lamp has no 'zzzzzz'.");
    EXPECT_EQ(message(lamp + "print(lamp[1])"), "'lamp' has names, not numbers: got 1");
}

TEST_F(BindingTest, ChecksEveryValue) {
    EXPECT_EQ(message(lamp + "lamp.available = true"), "lamp.available can only be read");
    const auto found = problem(lamp + "lamp.percent =\n  'bright'");
    EXPECT_EQ(found.message, "'percent' must be a number, got 'bright'");
    EXPECT_EQ(found.line, 3);
    EXPECT_EQ(message(lamp + "lamp.percent = 101"), "'percent' must be from 0 to 100, got 101");
    EXPECT_EQ(message(lamp + "lamp.percent = 0/0"),
              "'percent' must be a number, got nan, which is not a number");
    EXPECT_EQ(message(lamp + "lamp.percent = nil"), "'percent' must be a number, got nil");
    EXPECT_EQ(message(lamp + "lamp.blink({})"),
              "lamp.blink: 'times' must be a whole number, got a table");
    EXPECT_EQ(message(lamp + "lamp.blink(1.5)"),
              "lamp.blink: 'times' must be a whole number, got 1.5");
    EXPECT_EQ(message(lamp + "lamp.blink(1, 2)"), "lamp.blink: too many arguments");
    EXPECT_EQ(message(lamp + "lamp:blink(1)"), "write lamp.blink with a dot, not a colon");
    EXPECT_EQ(message(lamp + "lamp.on_switch(5)"),
              "lamp.on_switch: 'on_switch' must be a function, got 5");
}

TEST_F(BindingTest, ErrorsFromCppBecomeLuaErrors) {
    const auto found = problem(lamp + "lamp.blink()");
    EXPECT_EQ(found.message, "There is no lamp");
    EXPECT_EQ(found.line, 3);
    EXPECT_TRUE(run(lamp + "print(pcall(lamp.blink))")) << all_problems();
    EXPECT_EQ(printed, "false\tThere is no lamp\n");
}

TEST_F(BindingTest, EventsReachEveryListener) {
    ASSERT_TRUE(run(lamp + "lamp.on_switch(function(on) error('broken') end)\n"
                           "lamp.on_switch(function(on) print(on) end)\n"
                           "minnow.watch(function() return lamp.percent end, function()\n"
                           "  lamp.blink()\n"
                           "end)"))
        << all_problems();
    wait_for([&] { return !printed.empty(); });
    EXPECT_EQ(printed, "false\ntrue\n");
    ASSERT_EQ(problems.size(), 2U);
    EXPECT_EQ(problems[0].text(), "config.lua:3: error: broken\n    at config.lua:3\n"
                                  "    at config.lua:6\n"
                                  "    in on_switch of lamp.on_switch at config.lua:3");
}

TEST_F(BindingTest, CallbacksOutliveNothing) {
    ASSERT_TRUE(run(lamp + "lamp.on_switch(function(on) print(on) end)"));
    engine.reset();
    auto &service = static_cast<api::Lamp &>(*modules->get(*modules->find("lamp")));
    service.on_switch.emit(true);
    EXPECT_EQ(printed, "");
}

TEST_F(BindingTest, SimulatesWithSampleValues) {
    restart({.simulate = true, .rehearse = true});
    ASSERT_TRUE(run(lamp + "print(lamp.available, lamp.percent, lamp.color)\n"
                           "lamp.percent = 20\n"
                           "lamp.blink(3)\n"
                           "lamp.on_switch(function(on) print('switch', on) end)\n"))
        << all_problems();
    EXPECT_EQ(printed, "true\t80\twarm\n");
    for (const auto &callback : engine->take_rehearsals()) {
        callback();
    }
    EXPECT_TRUE(printed.ends_with("switch\ttrue\n"));
    EXPECT_EQ(message(lamp + "lamp.percent = 200"), "'percent' must be from 0 to 100, got 200");
    EXPECT_EQ(Reactor::edges(), 0U);
}

TEST_F(BindingTest, ObjectsKnowWhenTheyAreGone) {
    ASSERT_TRUE(run(
        "local minnow = require('minnow')\n"
        "local shared = minnow.state { timer = false }\n"
        "minnow.command('make', function()\n"
        "  shared.timer = minnow.after(1000, function() end)\n"
        "end)\n"
        "minnow.watch(function()\n"
        "  print(shared.timer and shared.timer.exists)\n"
        "end)\n"
        "minnow.command('read', function() return tostring(shared.timer.running) end)\n"
        "minnow.command('same', function() return tostring(shared.timer == shared.timer) end)\n"))
        << all_problems();
    {
        Scope scope;
        const Engine::InScope inside(*engine, scope);
        ASSERT_TRUE(engine->run_command("make", {}));
        Reactor::run_effects();
        EXPECT_EQ(printed, "false\ntrue\n");
        EXPECT_EQ(engine->run_command("read", {}).value(), "true");
        EXPECT_EQ(engine->run_command("same", {}).value(), "true");
    }
    Reactor::run_effects();
    EXPECT_EQ(printed, "false\ntrue\nfalse\n");
    EXPECT_EQ(
        engine->run_command("read", {}).error().message,
        "config.lua:9: this timer is gone. To find out before using it, check its 'exists' field");
}

TEST_F(BindingTest, TimersRunInOrderAndCanBeStopped) {
    ASSERT_TRUE(run("local minnow = require('minnow')\n"
                    "local count = 0\n"
                    "local every\n"
                    "every = minnow.every(0.1, function()\n"
                    "  count = count + 1\n"
                    "  print('every', count)\n"
                    "  if count == 3 then every:stop() end\n"
                    "end)\n"
                    "minnow.after(0, function() print('after') end)\n"
                    "local never = minnow.after(0.01, function() print('never') end)\n"
                    "never:stop()\n"
                    "print(never.running, every.running)\n"
                    "never:restart()\n"
                    "never:stop()\n"
                    "minnow.after(0.5, function() print('end') end)"))
        << all_problems();
    wait_for([&] { return printed.ends_with("end\n"); });
    EXPECT_EQ(printed, "false\ttrue\nafter\nevery\t1\nevery\t2\nevery\t3\nend\n");
}

TEST_F(BindingTest, TimersThatStartEachOtherSlowDown) {
    for (const std::string text : {
             "local function again() next() minnow.after(0, again) end again()",
             "local timer timer = minnow.after(0, function() next() timer:restart() end)",
             // Through a value that something else watches.
             "local shared = minnow.state { turn = 0 }\n"
             "minnow.watch(function() return shared.turn end, function()\n"
             "  next() minnow.after(0, function() shared.turn = shared.turn + 1 end)\n"
             "end)\n"
             "shared.turn = 1",
         }) {
        restart();
        loop->turn({});
        const auto begin = Loop::Clock::now();
        EXPECT_TRUE(run(
            "local minnow = require('minnow')\n"
            "local count = 0\n"
            "local function next() count = count + 1 if count == 15 then print(count) end end\n" +
            text))
            << all_problems();
        wait_for([&] { return !printed.empty(); });
        EXPECT_GE(Loop::Clock::now() - begin, std::chrono::milliseconds(300)) << text;
    }
    // Many at once are not a chain, so none of them waits.
    restart();
    EXPECT_TRUE(run("local minnow = require('minnow')\n"
                    "local count = 0\n"
                    "minnow.after(0, function()\n"
                    "  for _ = 1, 1000 do minnow.after(0, function() count = count + 1 end) end\n"
                    "  minnow.after(0.09, function() print(count) end)\n"
                    "end)"));
    wait_for([&] { return !printed.empty(); });
    EXPECT_EQ(printed, "1000\n");
}

TEST_F(BindingTest, TimersLeaveNothingBehind) {
    ASSERT_TRUE(run("local minnow = require('minnow')\n"
                    "for i = 1, 2000 do minnow.after(0, function() end) end"));
    EXPECT_FALSE(engine->config_scope().empty());
    engine->collect_garbage();
    EXPECT_FALSE(engine->config_scope().empty());
    ASSERT_TRUE(run("local minnow = require('minnow')\n"
                    "minnow.after(0.01, function() print('done') end)"));
    wait_for([&] { return printed == "done\n"; });
    engine->collect_garbage();
    EXPECT_TRUE(engine->config_scope().empty());
}

TEST_F(BindingTest, Commands) {
    ASSERT_TRUE(run("local minnow = require('minnow')\n"
                    "minnow.command('add', function(a, b) return a + b end)\n"
                    "minnow.command('fail', function() error('no luck') end)"));
    EXPECT_EQ(engine->run_command("add", {"1", "2"}).value(), "3");
    EXPECT_EQ(engine->run_command("ad", {}).error().message,
              "There is no command 'ad'. Did you mean 'add'?");
    EXPECT_EQ(engine->run_command("fail", {}).error().message, "config.lua:3: no luck");
    EXPECT_EQ(problems.back().trace.back(), "in the command fail at config.lua:3");
    EXPECT_EQ(message("require('minnow').command('add', print)"),
              "there is already a command called 'add'");
    EXPECT_NE(message("require('minnow').command('a b', print)").find("letters"),
              std::string::npos);
}

TEST_F(BindingTest, Log) {
    ASSERT_TRUE(
        run("local minnow = require('minnow')\nminnow.log('hi', 'warning')\nminnow.log(5)"));
    EXPECT_EQ(printed, "hi\n5\n");
    EXPECT_EQ(message("require('minnow').log('hi', 'warnin')"),
              "minnow.log: 'level' must be 'info', 'warning' or 'error', got 'warnin'");
    EXPECT_EQ(problems[0].suggestion, "warning");
}

} // namespace
} // namespace minnow::script
