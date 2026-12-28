#include "fixture.hpp"

namespace minnow::script {
namespace {

class StateTest : public ScriptTest {
  protected:
    // Runs a text with a watch that prints the result of an expression, and
    // then a change. Returns what the change caused to be printed.
    std::string change(const std::string &initial, const std::string &expression,
                       const std::string &work) {
        restart();
        EXPECT_TRUE(run("local minnow = require('minnow')\nlocal s = minnow.state(" + initial +
                        ")\nminnow.watch(function() print(" + expression +
                        ") end)\nminnow.command('go', function() " + work + " end)"))
            << all_problems();
        printed.clear();
        EXPECT_TRUE(engine->run_command("go", {})) << all_problems();
        Reactor::run_effects();
        EXPECT_EQ(all_problems(), "");
        return printed;
    }
};

TEST_F(StateTest, WorksLikeATable) {
    EXPECT_TRUE(run("local minnow = require('minnow')\n"
                    "local plain = { 1, 2, 3, name = 'x', inner = { deep = { 5 } } }\n"
                    "local s = minnow.state(plain)\n"
                    "print(s == plain, type(s), #s, s.name, s.inner.deep[1], s.missing)\n"
                    "print(s.inner == s.inner, plain.inner == s.inner)\n"
                    "table.insert(s, 4) table.insert(s, 1, 0) print(table.concat(s, ','))\n"
                    "print(table.remove(s, 1), table.remove(s), #s)\n"
                    "table.sort(s, function(a, b) return a > b end) print(table.concat(s, ','))\n"
                    "print(table.unpack(s))\n"
                    "local n = 0 for k, v in pairs(s) do n = n + 1 end print(n)\n"
                    "for i, v in ipairs(s) do n = n + v end print(n)\n"
                    "print(next(s) ~= nil, next(minnow.state {}))\n"
                    "s.name = nil print(s.name)\n"
                    "for k in pairs(s) do s[k] = nil end print(next(s))\n"))
        << all_problems();
    EXPECT_EQ(printed, "true\ttable\t3\tx\t5\tnil\n"
                       "true\ttrue\n0,1,2,3,4\n0\t4\t3\n3,2,1\n3\t2\t1\n5\n11\n"
                       "true\tnil\nnil\nnil\n");
}

TEST_F(StateTest, ChangesAreSeen) {
    EXPECT_EQ(change("{ a = 1, b = 1 }", "s.a", "s.a = 2"), "2\n");
    EXPECT_EQ(change("{ a = 1, b = 1 }", "s.a", "s.b = 2"), "");
    EXPECT_EQ(change("{ a = 1 }", "s.a", "s.a = 1"), "");
    EXPECT_EQ(change("{ a = 1, b = 1 }", "s.a + s.b", "s.a = 2 s.b = 3 s.a = 4"), "7\n");
    EXPECT_EQ(change("{}", "s.new", "s.new = 'x'"), "x\n");
    EXPECT_EQ(change("{ a = 1 }", "s.a", "s.a = nil"), "nil\n");
    EXPECT_EQ(change("{ false }", "s[1]", "s[1.0] = true"), "true\n");
    // The same text at another address.
    EXPECT_EQ(change("{}", "s['item' .. 1]", "s['it' .. 'em' .. 1] = 5"), "5\n");
}

TEST_F(StateTest, TablesInside) {
    EXPECT_EQ(change("{ a = { b = { c = 1 } } }", "s.a.b.c", "s.a.b.c = 2"), "2\n");
    EXPECT_EQ(change("{ a = { b = 1 } }", "s.a.b", "s.a = { b = 5 }"), "5\n");
    EXPECT_EQ(change("{ a = { b = 1 } }", "s.a.b", "local t = { b = 1 } s.a = t t.b = 6"), "6\n");
    EXPECT_EQ(change("{ a = { b = 1 } }", "s.a and s.a.b", "s.a = nil"), "nil\n");
    // Tables after a deep one, and a table that is in two places.
    const std::string lists = "{ { { 1 } }, { 2 }, { { 3 } } }";
    EXPECT_EQ(change(lists, "s[2][1] + s[3][1][1]", "s[2][1] = 20"), "23\n");
    EXPECT_EQ(change(lists, "s[2][1] + s[3][1][1]", "s[3][1][1] = 30"), "32\n");
    EXPECT_EQ(change("(function() local t = { x = 1 } return { a = t, b = { t } } end)()",
                     "s.a == s.b[1], s.a.x", "s.b[1].x = 7"),
              "true\t7\n");
}

TEST_F(StateTest, Lists) {
    EXPECT_EQ(change("{ list = {} }", "#s.list", "table.insert(s.list, 'x')"), "1\n");
    EXPECT_EQ(change("{ list = { 1, 2 } }", "#s.list", "table.remove(s.list)"), "1\n");
    EXPECT_EQ(change("{ list = { 1, 2 } }", "#s.list", "s.list[1] = 5"), "");
    EXPECT_EQ(change("{ list = { 1, 2 } }", "table.concat(s.list, ',')", "s.list[1] = 5"), "5,2\n");
    EXPECT_EQ(change("{ list = { 3, 1, 2 } }", "table.concat(s.list, ',')", "table.sort(s.list)"),
              "1,2,3\n");
    EXPECT_EQ(change("{ t = { a = 1 } }",
                     "(function() local n = 0 for _ in pairs(s.t) do n = n + 1 end return n end)()",
                     "s.t.b = 2"),
              "2\n");
    EXPECT_EQ(change("{ t = { 1, 2 } }",
                     "(function() local n = 0 for _, v in ipairs(s.t) do n = n + v end "
                     "return n end)()",
                     "s.t[2] = 5"),
              "6\n");
    EXPECT_EQ(change("{ t = {} }", "next(s.t) == nil", "s.t.x = 1"), "false\n");
}

TEST_F(StateTest, WatchForChangedValues) {
    ASSERT_TRUE(run("local minnow = require('minnow')\n"
                    "local s = minnow.state { a = 1, b = 1, list = {} }\n"
                    "minnow.watch(function() return s.a + s.b end, function(new, old)\n"
                    "  print(new, old)\n"
                    "end)\n"
                    "minnow.watch(function() return s.list end, function(new) print(#new) end)\n"
                    "minnow.command('same', function() s.a = 2 s.b = 0 end)\n"
                    "minnow.command('other', function() s.a = 5 end)\n"
                    "minnow.command('list', function() table.insert(s.list, 1) end)\n"));
    const auto after = [&](const char *command) {
        printed.clear();
        EXPECT_TRUE(engine->run_command(command, {}));
        Reactor::run_effects();
        return printed;
    };
    EXPECT_EQ(printed, "");
    EXPECT_EQ(after("same"), "");
    EXPECT_EQ(after("other"), "5\t2\n");
    EXPECT_EQ(after("list"), "1\n");
    EXPECT_EQ(all_problems(), "");
}

TEST_F(StateTest, WatchMayReturnNothing) {
    ASSERT_TRUE(run("local minnow = require('minnow')\n"
                    "local s = minnow.state { a = nil, b = false }\n"
                    "minnow.watch(function() return s.a end, function(n, o) print('a', n, o) end)\n"
                    "minnow.watch(function() return s.b end, function(n, o) print('b', n, o) end)\n"
                    "minnow.command('go', function() s.a = false s.b = nil end)"));
    ASSERT_TRUE(engine->run_command("go", {}));
    Reactor::run_effects();
    EXPECT_EQ(printed, "a\tfalse\tnil\nb\tnil\tfalse\n");
}

TEST_F(StateTest, Computed) {
    ASSERT_TRUE(run("local minnow = require('minnow')\n"
                    "local s = minnow.state { a = 1, b = 2 }\n"
                    "local sum = minnow.computed(function() print('work') return s.a + s.b end)\n"
                    "print(sum(), sum())\n"
                    "minnow.watch(function() print('sum', sum()) end)\n"
                    "minnow.command('swap', function() s.a, s.b = s.b, s.a end)\n"
                    "minnow.command('more', function() s.a = s.a + 1 end)\n"))
        << all_problems();
    EXPECT_EQ(printed, "work\n3\t3\nsum\t3\n");
    printed.clear();
    ASSERT_TRUE(engine->run_command("swap", {}));
    Reactor::run_effects();
    EXPECT_EQ(printed, "work\n");
    ASSERT_TRUE(engine->run_command("more", {}));
    Reactor::run_effects();
    EXPECT_EQ(printed, "work\nwork\nsum\t4\n");
}

TEST_F(StateTest, ComputedWithProblems) {
    EXPECT_EQ(message("local minnow = require('minnow')\n"
                      "local a a = minnow.computed(function() return a() end)\n"
                      "a()"),
              "this computed value needs itself");
    EXPECT_EQ(problem("local minnow = require('minnow')\n"
                      "local s = minnow.state { x = false }\n"
                      "local bad = minnow.computed(function() return s.x.y end)\n"
                      "bad()")
                  .line,
              3);
    EXPECT_NE(message("local minnow = require('minnow')\n"
                      "local s = minnow.state { x = false }\n"
                      "local bad = minnow.computed(function() s.x = 1 end)\n"
                      "bad()")
                  .find("may only read"),
              std::string::npos);
}

TEST_F(StateTest, ComputedValuesNobodyHoldsStillUpdate) {
    ASSERT_TRUE(run("local minnow = require('minnow')\n"
                    "local s = minnow.state { a = 1 }\n"
                    "minnow.watch(function()\n"
                    "  local value = minnow.computed(function() return s.a end)\n"
                    "  print(value())\n"
                    "end)\n"
                    "minnow.command('go', function() s.a = s.a + 1 end)"));
    for (const auto *expected : {"1\n", "1\n2\n", "1\n2\n3\n"}) {
        EXPECT_EQ(printed, expected);
        engine->collect_garbage();
        ASSERT_TRUE(engine->run_command("go", {}));
        Reactor::run_effects();
    }
    EXPECT_EQ(all_problems(), "");
}

TEST_F(StateTest, EndlessWatch) {
    const auto found = message("local minnow = require('minnow')\n"
                               "local s = minnow.state { n = 0 }\n"
                               "minnow.watch(function() s.n = s.n + 1 end)");
    EXPECT_NE(found.find("would never end"), std::string::npos);
}

TEST_F(StateTest, HostileTables) {
    EXPECT_EQ(message("require('minnow').state(5)"),
              "minnow.state needs a table with values, such as minnow.state { open = false }");
    EXPECT_TRUE(run("local minnow = require('minnow')\n"
                    "local loop = {} loop.self = loop loop.list = { loop }\n"
                    "local s = minnow.state(loop)\n"
                    "print(s.self == s, s.list[1] == s)\n"
                    "local mine = setmetatable({ x = 1 }, { __index = { y = 2 } })\n"
                    "s.mine = mine print(s.mine == mine, s.mine.y)\n"
                    "local deep = {} local t = deep for i = 1, 5000 do t.t = {} t = t.t end\n"
                    "s.deep = deep\n"
                    "print(pcall(function() s[nil] = 1 end))\n"
                    "print(pcall(function() s[0/0] = 1 end))\n"
                    "print(getmetatable(s), pcall(setmetatable, s, {}))\n"
                    "s[minnow] = 1 s[true] = 2 s[1.5] = 3 print(s[minnow], s[true], s[1.5])"))
        << all_problems();
    EXPECT_TRUE(printed.starts_with("true\ttrue\ntrue\t2\nfalse\t"));
    EXPECT_TRUE(printed.ends_with("1\t2\t3\n"));
}

} // namespace
} // namespace minnow::script
