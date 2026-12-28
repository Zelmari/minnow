#include "stage.hpp"

#include <ctime>
#include <gtest/gtest.h>

namespace minnow::script {
namespace {

using Ui = Stage;

TEST_F(Ui, BuildsNestedElements) {
    EXPECT_TRUE(show_content("local extra = false", R"(ui.row {
        id = "main", gap = 4,
        ui.text { "one", color = "#ff0000", size = 20 },
        extra and ui.text { "never" },
        nil,
        { ui.text { "two" }, { "three" } },
        ui.button { "four", id = "b" },
        ui.spacer(),
        ui.column { ui.text("five") },
    })"));
    EXPECT_EQ(content(), "row#main[text'one' text'two' text'three' button#b'four' spacer "
                         "column[text'five']]");
    EXPECT_EQ(all_problems(), "");
    EXPECT_EQ(node("main").get(ui::Prop::gap).number(), 4);
    EXPECT_EQ(node("main").child(0)->get(ui::Prop::color).color(), (paint::Color{255, 0, 0, 255}));
}

TEST_F(Ui, FunctionsKeepOptionsUpToDate) {
    show_content(R"(shared = minnow.state { name = "Ada", wide = false })", R"(ui.row {
        ui.text { function() return "Hello " .. shared.name end, id = "t",
                  width = function() return shared.wide and 200 or nil end,
                  hover = { color = function() return shared.wide and "#00ff00" or "#0000ff" end } },
    })");
    EXPECT_EQ(content(), "row[text#t'Hello Ada']");
    auto &text = node("t");
    const auto width = text.get(ui::Prop::width);
    then("shared.name = 'Grace' shared.wide = true");
    EXPECT_EQ(content(), "row[text#t'Hello Grace']");
    EXPECT_EQ(&node("t"), &text);
    EXPECT_EQ(text.get(ui::Prop::width).number(), 200);
    then("shared.wide = false");
    update();
    EXPECT_EQ(text.get(ui::Prop::width), width);
    EXPECT_EQ(all_problems(), "");
}

TEST_F(Ui, EachKeepsAndMovesElements) {
    show_content(R"(
        shared = minnow.state { { id = 1, name = "a" }, { id = 2, name = "b" }, { id = 3, name = "c" } }
        made = 0)",
                 R"(ui.row {
        ui.text { "first" },
        ui.each { items = function() return shared end, key = "id", function(item, position)
            made = made + 1
            return ui.text { function() return item.name end, id = "item-" .. item.id }
        end },
        ui.text { "last" },
    })");
    EXPECT_EQ(content(),
              "row[text'first' text#item-1'a' text#item-2'b' text#item-3'c' text'last']");
    const auto *a = &node("item-1");
    const auto *c = &node("item-3");
    then("local x = table.remove(shared, 3) table.insert(shared, 1, x)");
    EXPECT_EQ(content(),
              "row[text'first' text#item-3'c' text#item-1'a' text#item-2'b' text'last']");
    EXPECT_EQ(&node("item-1"), a);
    EXPECT_EQ(&node("item-3"), c);
    then("table.remove(shared, 2) table.insert(shared, { id = 4, name = 'd' })");
    EXPECT_EQ(content(),
              "row[text'first' text#item-3'c' text#item-2'b' text#item-4'd' text'last']");
    then("shared[2].name = 'B' print(made)");
    EXPECT_EQ(content(),
              "row[text'first' text#item-3'c' text#item-2'B' text#item-4'd' text'last']");
    EXPECT_EQ(printed, "4\n");
    then("while #shared > 0 do table.remove(shared) end");
    EXPECT_EQ(content(), "row[text'first' text'last']");
    EXPECT_EQ(all_problems(), "");
}

// Lists that are made new each time are common.
TEST_F(Ui, EachRecognisesEntriesByKey) {
    show_content(R"(
        shared = minnow.state { order = { "x", "y" }, suffix = "" }
        made = 0
        function helper()
            local list = {}
            for _, name in ipairs(shared.order) do
                list[#list + 1] = { id = name, label = name .. (name == "x" and shared.suffix or "") }
            end
            return list
        end)",
                 R"(ui.row { ui.each { items = helper, key = "id", function(item)
        made = made + 1
        return ui.text { item.label, id = item.id }
    end } })");
    EXPECT_EQ(content(), "row[text#x'x' text#y'y']");
    const auto *y = &node("y");
    then("shared.order = { 'y', 'x' }");
    EXPECT_EQ(content(), "row[text#y'y' text#x'x']");
    EXPECT_EQ(&node("y"), y);
    then("print(made) shared.suffix = '!'");
    EXPECT_EQ(content(), "row[text#y'y' text#x'x!']");
    EXPECT_EQ(&node("y"), y);
    then("print(made)");
    EXPECT_EQ(printed, "2\n3\n");
    EXPECT_EQ(all_problems(), "");
}

// Compares with the obvious way of doing it.
TEST_F(Ui, EachFollowsRandomChanges) {
    show_content(R"(
        shared = minnow.state { list = {} }
        math.randomseed(7)
        function helper()
            local list, used = {}, {}
            for i = 1, math.random(0, 12) do
                local n = math.random(1, 15)
                if not used[n] then used[n] = true list[#list + 1] = n end
            end
            shared.list = list
            return table.concat(list, " ")
        end)",
                 R"(ui.row {
        "<",
        ui.each { items = function() return shared.list end, function(n)
            if n == 13 then return nil end
            if n % 5 == 0 then
                return ui.each { items = function() return { n, n } end, key = function() return {} end,
                                 function(m) return ui.text { m } end }
            end
            return ui.text { n }
        end },
        ui.each { items = function() return shared.list end, function(n) return ui.text { -n } end },
        ">",
    })");
    for (int i = 0; i < 300; ++i) {
        printed.clear();
        then("print(helper())");
        std::string wanted = "row[text'<'", second;
        for (std::size_t at = 0; at + 1 < printed.size();) {
            const auto end = printed.find_first_of(" \n", at);
            const auto n = std::stoi(printed.substr(at, end - at));
            const auto text = " text'" + std::to_string(n) + "'";
            wanted += n == 13 ? "" : n % 5 == 0 ? text + text : text;
            second += " text'-" + std::to_string(n) + "'";
            at = end + 1;
        }
        ASSERT_EQ(content(), wanted + second + " text'>']") << i;
    }
    EXPECT_EQ(all_problems(), "");
}

TEST_F(Ui, EachGoesOnWhenAnEntryIsBroken) {
    show_content("shared = minnow.state { { n = 1 }, { n = 'x' }, { n = 3 } }", R"(ui.row {
        ui.each { items = function() return shared end, function(item)
            return ui.text { item.n + 1 }
        end } })");
    EXPECT_EQ(content(), "row[text'2' text'4']");
    EXPECT_NE(all_problems().find("attempt to add a 'string' with a 'number'"), std::string::npos)
        << all_problems();
    then("shared[2].n = 2");
    EXPECT_EQ(content(), "row[text'2' text'3' text'4']");
}

TEST_F(Ui, EachKeepsItsElementsWhenTheListIsBroken) {
    show_content("shared = minnow.state { list = { 1, 2 } }", R"(ui.row {
        ui.each { items = function() return shared.list end, function(n) return ui.text { n } end }
    })");
    EXPECT_EQ(content(), "row[text'1' text'2']");
    then("shared.list = 5");
    EXPECT_EQ(content(), "row[text'1' text'2']");
    then("shared.list = { 3 }");
    EXPECT_EQ(content(), "row[text'3']");
    then("shared.list = nil");
    EXPECT_EQ(content(), "row");
    then("shared.list = { a = 1 }");
    EXPECT_EQ(content(), "row");
    EXPECT_EQ(problem_lines(), R"(4:19 'items' must return a list, got a number
4:19 'items' must return a list, but the first key of this table is 'a'. Go through it with pairs() and put what you need into a list
)");
}

TEST_F(Ui, EachWarnsAboutEqualKeysAndTooManyEntries) {
    show_content(
        "shared = minnow.state { list = { { id = 1 }, { id = 2 }, { id = 1 } }, size = 1 }",
        R"(ui.row {
        ui.each { items = function() return shared.list end, key = "id",
                  function(item) return ui.text { item.id } end },
        ui.each { items = function() return {} end,
                  key = "id", function() end },
    })");
    EXPECT_EQ(content(), "row[text'1' text'2' text'1']");
    then("shared.list = { { id = 1 }, { id = 1 }, { id = 2 }, {} }");
    EXPECT_EQ(content(), "row[text'1' text'1' text'2' text'']");
    EXPECT_EQ(
        problem_lines(),
        R"(4:62 entries 1 and 3 of the list have the same 'key', 1. Choose a field that is different for each
4:62 entries 1 and 2 of the list have the same 'key', 1. Choose a field that is different for each
4:62 entry 4 of the list has no value for 'key'
)");
}

TEST_F(Ui, EachShowsAtMostTenThousandEntries) {
    restart_with_windows({.time_limit = std::chrono::minutes(1)});
    show_content("shared = {} for i = 1, 10001 do shared[i] = 1 end", R"(ui.row { id = "long",
        ui.each { items = function() return shared end,
                  function() return ui.text { "" } end } })");
    EXPECT_EQ(node("long").child_count(), 10000U);
    EXPECT_EQ(
        problem_lines(),
        R"(4:0 this list has 10001 entries, and only the first 10000 are shown. For long lists, use ui.list
)");
}

// Each of these would crash or never end without a limit.
TEST_F(Ui, StopsWhatContainsItself) {
    const std::vector<std::pair<std::string, std::string>> endless{
        {"function made() return ui.when { condition = function() return true end, made } end",
         "2:0 ui.when is inside of itself 101 times"},
        {"function made() return ui.each { items = { 1 }, made } end\n"
         "local each = made made = function() return ui.row { each() } end",
         "3:0 ui.row is inside of itself 51 times"},
        {"function made() return ui.column {\n"
         "    ui.each { items = { 'a', 'b', 'c' }, made } } end",
         "2:0 ui.column is inside of itself 51 times"},
        {"function made() return ui.row { visible = function() return true end,\n"
         "    ui.each { items = { 1, 2 }, made } } end",
         "2:0 ui.row is inside of itself 51 times"},
        {"local row = ui.row {} for _ = 1, 26 do row = ui.row { row, row } end\n"
         "function made() return row end",
         "2:0 ui.row is inside of itself 22 times"},
        {"local list = {} for _ = 1, 40 do list = { list, list } end\n"
         "function made() return ui.row { list } end",
         "3:0 a table is inside of itself 38 times"},
        {"local list = {} list[1] = list list[2] = list\n"
         "function made() return ui.row { list } end",
         "3:0 entry 1 of ui.row is a plain table"},
        {"local all = {} for i = 1, 1000 do all[i] = ui.text { 'x' } end\n"
         "local rows = {} for i = 1, 60 do rows[i] = ui.row(all) end\n"
         "function made() return ui.column(rows) end",
         "2:0 this makes more than 50000 elements at once. For long lists, use ui.list"},
    };
    for (const auto &[text, expected] : endless) {
        restart_with_windows({.time_limit = std::chrono::minutes(1)});
        show(text + "\nui.panel { open = true, content = made }");
        update();
        EXPECT_TRUE(problem_lines().starts_with(expected)) << text << "\n" << problem_lines();
        EXPECT_EQ(problems.size(), 1U) << problem_lines();
        // It shows a few levels, but nothing of what is too much.
        EXPECT_LT(context.node_count(), 100U) << text;
    }
}

// Laying out what a slow computer has made until then would take much longer.
TEST_F(Ui, ShowsNothingOfWhatContainsItselfWhenTimeRunsOut) {
    restart_with_windows({.time_limit = std::chrono::milliseconds(50)});
    show(R"(
local row = ui.row {} for _ = 1, 26 do row = ui.row { row, row } end
ui.panel { open = true, content = function() return row end })");
    update();
    ASSERT_EQ(problems.size(), 1U) << problem_lines();
    EXPECT_TRUE(problems[0].message.contains("ui.row is inside of itself")) << problem_lines();
    EXPECT_LT(context.node_count(), 100U);
}

TEST_F(Ui, FunctionsMayShowThemselvesAFewTimes) {
    show(R"(
local function tree(depth)
    return ui.column { ui.text { depth }, ui.each {
        items = function() return depth < 5 and { depth + 1, depth + 2 } or {} end, tree } }
end
ui.panel { open = true, content = function() return tree(1) end })");
    update();
    EXPECT_EQ(problem_lines(), "");
    EXPECT_EQ(context.node_count(), 31U);
}

// Each element is quick, but there is always another one.
TEST_F(Ui, StopsWorkThatIsRepeatedForEachElement) {
    restart_with_windows({.time_limit = std::chrono::milliseconds(50)});
    show(R"(
local function slow() for i = 1, 20000 do end return "x" end
shared = minnow.state { list = {} }
ui.panel { open = true, content = function()
    return ui.column { ui.each { items = function() return shared.list end,
                                 function() return ui.text { slow } end } }
end })");
    update();
    then("local list = {} for i = 1, 10000 do list[i] = i end shared.list = list");
    const auto begin = std::clock();
    update();
    EXPECT_LT(std::clock() - begin, 5 * CLOCKS_PER_SEC);
    ASSERT_EQ(problems.size(), 1U) << problem_lines();
    EXPECT_TRUE(problems[0].message.contains("repeated for each element")) << problem_lines();
    // It works again with less.
    problems.clear();
    then("shared.list = { 1, 2 }");
    update();
    EXPECT_EQ(problem_lines(), "");
    EXPECT_EQ(content(), "column[text'x' text'x']");
}

TEST_F(Ui, FillsVeryLongLists) {
    show_content("", R"(ui.list { id = "list", items = { 1, 2, 3 }, height = 20, row_height = 20,
        function() end })");
    update();
    auto &list = node("list");
    const auto number = list.get(ui::Prop::on_row).index();
    std::vector<ui::NodePtr> rows;
    for (std::size_t i = 0; i < 90000; ++i) {
        rows.push_back(context.create(ui::Type::column));
        engine->elements()->fill_row(list, number, i % 3, *rows.back());
    }
    EXPECT_EQ(problem_lines(), "");
}

TEST_F(Ui, WhenCreatesAndRemoves) {
    show_content("shared = minnow.state { on = false, n = 1 }", R"(ui.row {
        ui.when { condition = function() return shared.on end,
                  function() return ui.text { function() return shared.n end } end,
                  otherwise = function() return ui.text { "off" } end },
        ui.when { condition = function() return shared.on end, function() return ui.icon {} end },
        ui.text { "end" },
    })");
    EXPECT_EQ(content(), "row[text'off' text'end']");
    then("shared.on = true");
    EXPECT_EQ(content(), "row[text'1' icon text'end']");
    then("shared.n = 2");
    EXPECT_EQ(content(), "row[text'2' icon text'end']");
    then("shared.on = nil");
    EXPECT_EQ(content(), "row[text'off' text'end']");
    EXPECT_EQ(all_problems(), "");
}

// What is not visible is not made, and does not follow changes.
TEST_F(Ui, InvisibleElementsCostNothing) {
    show_content(R"(
        shared = minnow.state { open = false, n = 1 }
        made = 0)",
                 R"(ui.row {
        ui.column { id = "c", visible = function() return shared.open end, gap = 9,
            ui.text { function() made = 1 return shared.n end } },
    })");
    EXPECT_EQ(content(), "row[-column]");
    then("shared.open = true");
    EXPECT_EQ(content(), "row[column#c[text'1']]");
    then("shared.open = false");
    EXPECT_EQ(content(), "row[-column#c[text'1']]");
    then("shared.n = 5");
    EXPECT_EQ(content(), "row[-column#c[text'1']]");
    then("shared.open = true");
    EXPECT_EQ(content(), "row[column#c[text'5']]");
}

TEST_F(Ui, StatesCannotHideTheirElement) {
    show_content("", R"(ui.column {
        ui.text { "a", leave = { visible = true } },
        ui.text { "b", enter = { visible = false } },
        ui.text { "c", hover = { visible = function() return false end } },
        ui.text { "d", pressed = { focusable = true } },
        ui.text { "e", id = "e", enabled = false, disabled = { visible = false } },
    })");
    EXPECT_FALSE(node("e").get(ui::Prop::visible).boolean());
    const auto problems = all_problems();
    for (const auto *part :
         {"'leave' cannot change 'visible'. An element stays on screen by itself until its leave "
          "animation has ended",
          "'enter' cannot change 'visible'. It says where an animation begins",
          "'hover' cannot change 'visible'. Hiding the element would also end 'hover'",
          "'focusable' cannot be different in a state"}) {
        EXPECT_NE(problems.find(part), std::string::npos) << part << "\n" << problems;
    }
}

TEST_F(Ui, SidesCanHaveNames) {
    show_content("", R"(ui.row {
        ui.text { "a", id = "a", padding = { x = 12, y = 4 } },
        ui.text { "b", id = "b", margin = { x = 12, left = 2 } },
        ui.text { "c", padding = { z = 1 } },
    })");
    EXPECT_EQ(node("a").get(ui::Prop::padding).edges(), (paint::Edges{4, 12, 4, 12}));
    EXPECT_EQ(node("b").get(ui::Prop::margin).edges(), (paint::Edges{0, 12, 0, 2}));
    EXPECT_NE(all_problems().find("'padding' has an unknown entry 'z'"), std::string::npos)
        << all_problems();
}

TEST_F(Ui, StylesAreMerged) {
    show_content(R"(
        local base = { color = "#111111", padding = 3, hover = { color = "#222222", opacity = 0.5 } }
        local loud = { color = "#333333", hover = { color = "#444444" } })",
                 R"(ui.row {
        ui.text { "a", id = "a", style = base },
        ui.text { "b", id = "b", style = { base, false, loud }, padding = 7 },
    })");
    update();
    EXPECT_EQ(all_problems(), "");
    EXPECT_EQ(node("a").get(ui::Prop::padding).number(), 3);
    EXPECT_EQ(node("b").get(ui::Prop::padding).number(), 7);
    EXPECT_EQ(node("b").get(ui::Prop::color).color().red, 0x33);
    const auto box = node("b").box();
    node("b").tree()->pointer_move({box.x + 1, box.y + 1}, now);
    update();
    EXPECT_EQ(node("b").get(ui::Prop::color).color().red, 0x44);
    EXPECT_EQ(node("b").get(ui::Prop::opacity).number(), 0.5F);
}

TEST_F(Ui, HandlersRunAndMayRemoveTheirElement) {
    show_content("shared = minnow.state { { id = 'x' }, { id = 'y' } }", R"(ui.column {
        ui.each { items = function() return shared end, function(item)
            return ui.button { item.id, id = item.id, width = 50, height = 20, on_click = function(event)
                print(item.id, event.button, event.clicks, event.width, event.height)
                for i, other in ipairs(shared) do
                    if other == item then table.remove(shared, i) break end
                end
            end }
        end },
    })");
    click("x");
    EXPECT_EQ(printed, "x\tleft\t1\t50\t20\n");
    EXPECT_EQ(content(), "column[button#y'y']");
    click("y");
    EXPECT_EQ(content(), "column");
    EXPECT_EQ(all_problems(), "");
}

TEST_F(Ui, ABrokenHandlerStopsNothing) {
    show_content("shared = minnow.state { n = 0 }", R"(ui.row {
        ui.button { "bad", id = "bad", width = 50, height = 20, on_click = function()
            shared.n = shared.n + 1
            local nothing
            nothing.field = 1
        end },
        ui.text { function() return shared.n end },
    })");
    click("bad");
    click("bad");
    EXPECT_EQ(content(), "row[button#bad'bad' text'2']");
    // The same problem is not reported again so soon.
    ASSERT_EQ(problems.size(), 1U);
    EXPECT_NE(problems[0].text().find("in on_click of ui.button"), std::string::npos)
        << problems[0].text();
}

TEST_F(Ui, EntriesCannotTakeTheFocusFromEachOtherForever) {
    show_content("local count = 0", R"(ui.column {
        ui.button { "go", id = "go", width = 50, height = 20,
            on_click = function() ui.find("a"):focus() end },
        ui.entry { id = "a", on_blur = function() count = count + 1 print(count) ui.find("a"):focus() end },
        ui.entry { id = "b", on_blur = function() count = count + 1 print(count) ui.find("b"):focus() end },
    })");
    click("go");
    EXPECT_EQ(all_problems(), "");
    node("b").focus();
    ASSERT_EQ(problems.size(), 1U) << all_problems();
    EXPECT_NE(problems[0].message.find("take the focus from each other"), std::string::npos)
        << all_problems();
    EXPECT_GT(problems[0].line, 0);
    EXPECT_NE(printed, "");
    EXPECT_EQ(printed.find("20"), std::string::npos) << printed;
}

TEST_F(Ui, ReportsWrongOptionsAndGoesOn) {
    show_content("", R"(ui.row {
        ui.text { "a", colour = "#ff0000" },
        ui.text { "b", color = "red", size = "large" },
        ui.text { "c", on_clik = function() end, grow = -5 },
        ui.slider { valu = 3 },
        ui.icon { "firefox" },
        ui.row { gap = 3, { gap = 4 } },
        ui.text { "d", items = {} },
    })");
    EXPECT_EQ(content(), "row[text'a' text'b' text'c' slider icon row text'd']");
    std::vector<std::string> messages;
    for (const auto &problem : problems) {
        messages.push_back(std::to_string(problem.line) + ":" + std::to_string(problem.column) +
                           " " + problem.message);
    }
    std::ranges::sort(messages);
    std::string all;
    for (const auto &message : messages) {
        all += message + "\n";
    }
    EXPECT_EQ(all,
              R"(10:24 Unknown option 'items' for ui.text.
4:24 Unknown option 'colour' for ui.text. Did you mean 'color'?
5:33 ui.text: 'color' must be written like "#ff8800", got 'red'. Did you mean '#ff0000'?
5:39 ui.text: 'size' must be a number, got 'large'
6:24 Unknown option 'on_clik' for ui.text. Did you mean 'on_click'?
6:50 ui.text: 'grow' must be from 0 to 10000, got -5
7:21 Unknown option 'valu' for ui.slider. Did you mean 'value'?
8:0 ui.icon cannot have anything inside. Write ui.icon { name = ... }
9:0 entry 1 of ui.row is a plain table, not an element. Is there a ui.row or something like it missing before it?
)");
}

TEST_F(Ui, ListsMakeVisibleRowsOnly) {
    show_content("shared = minnow.state {} for i = 1, 1000 do shared[i] = { n = i } end made = 0",
                 R"(ui.list { id = "l", height = 100, width = 100, row_height = 20,
        items = function() return shared end,
        function(item, position)
            made = made + 1
            return ui.text { function() return position .. ":" .. item.n end }
        end,
    })");
    update();
    EXPECT_EQ(all_problems(), "");
    EXPECT_EQ(node("l").get(ui::Prop::count).number(), 1000);
    then("print(made < 20)");
    EXPECT_EQ(printed, "true\n");
    const auto text = [&](std::size_t row) {
        const auto json = node("l").tree()->dump();
        return json.find("\"" + std::to_string(row) + ":") != std::string::npos;
    };
    EXPECT_TRUE(text(1));
    EXPECT_FALSE(text(500));
    then("ui.find('l'):scroll_to_row(500)");
    EXPECT_TRUE(text(500));
    EXPECT_FALSE(text(1));
    then("shared[500].n = 'changed'");
    EXPECT_NE((update(), node("l").tree()->dump()).find("500:changed"), std::string::npos);
    then("while #shared > 3 do shared[#shared] = nil end");
    update();
    EXPECT_EQ(node("l").get(ui::Prop::count).number(), 3);
    EXPECT_TRUE(text(3));
    EXPECT_EQ(all_problems(), "");
}

TEST_F(Ui, FindGivesElementsThatCanGoAway) {
    show_content("shared = minnow.state { on = true }", R"(ui.row {
        ui.when { condition = function() return shared.on end,
                  function() return ui.entry { id = "e", width = 100, text = "typed" } end },
    })");
    update();
    then("made = ui.find('e') print(made.text, made == ui.find('e'), ui.find('x')) made:clear() "
         "made:focus()");
    EXPECT_EQ(printed, "typed\ttrue\tnil\n");
    EXPECT_EQ(node("e").text(), "");
    EXPECT_EQ(node("e").tree()->focused(), &node("e"));
    then("shared.on = false");
    update();
    EXPECT_FALSE(run(globals + std::string("made:clear()"), "later.lua"));
    ASSERT_EQ(problems.size(), 1U);
    EXPECT_NE(problems[0].message.find("no longer on screen"), std::string::npos)
        << problems[0].message;
}

TEST_F(Ui, PiecesAreMadeAgainWhenTheyReadDirectly) {
    show_content("shared = minnow.state { tab = 'a', n = 1 }", R"(
        shared.tab == "a" and ui.text { function() return "a" .. shared.n end }
        or ui.row { ui.text { "other" } })");
    EXPECT_EQ(content(), "text'a1'");
    then("shared.tab = 'b'");
    EXPECT_EQ(content(), "row[text'other']");
    then("shared.tab = 'a' shared.n = 3");
    EXPECT_EQ(content(), "text'a3'");
    EXPECT_EQ(all_problems(), "");
}

TEST_F(Ui, ContentExistsForEachMonitor) {
    monitors = {"DP-1", "DP-2"};
    show(R"(ui.bar { height = 30, background = "#112233", padding = 5, content = function(monitor)
        return ui.text { monitor.name }
    end })");
    EXPECT_EQ(content("bar"), "text'DP-1'");
    EXPECT_EQ(outline(*find("bar", 1)->tree.root().child(0)), "text'DP-2'");
    EXPECT_EQ(find("bar")->tree.root().get(ui::Prop::padding).number(), 5);
    EXPECT_EQ(std::get<api::BarOptions>(find("bar")->window.options()).height, 30.0);
    EXPECT_EQ(all_problems(), "");
}

TEST_F(Ui, WindowsOpenAndClose) {
    show(R"(
        shared = minnow.state { height = 30 }
        helper = ui.panel { id = "p", position = "top_right", margin = { 1, 2 }, width = "fill",
            monitor = "DP-1", height = function() return shared.height end,
            on_open = function() print("open") end, on_close = function() print("close") end,
            content = function() return ui.text { "x" } end }
        print(helper.id, helper.is_open)
        minnow.watch(function() print("now", helper.is_open) end))");
    EXPECT_EQ(content("p"), "closed");
    EXPECT_EQ(printed, "p\tfalse\nnow\tfalse\n");
    printed.clear();
    then("helper:open()");
    EXPECT_EQ(content("p"), "text'x'");
    EXPECT_EQ(printed, "now\ttrue\nopen\n");
    const auto &window = find("p")->window;
    const auto &options = std::get<api::PanelOptions>(window.options());
    EXPECT_EQ(options.margin, (api::Edges{1, 2, 1, 2}));
    EXPECT_EQ(options.position, api::PanelPosition::top_right);
    EXPECT_EQ(options.width, (api::Length{.fill = true}));
    EXPECT_EQ(options.monitor.names, std::vector<std::string>{"DP-1"});
    EXPECT_EQ(options.height, (api::Length{.pixels = 30}));
    log.clear();
    then("shared.height = 50");
    update();
    EXPECT_EQ(log, "~p ");
    EXPECT_EQ(options.height, (api::Length{.pixels = 50}));
    then("shared.height = 'high'");
    update();
    ASSERT_EQ(problems.size(), 1U);
    EXPECT_NE(problems[0].message.find("'height' must be a number or \"fill\""), std::string::npos)
        << problems[0].message;
    EXPECT_EQ(options.height, (api::Length{.pixels = 50}));
    printed.clear();
    then("helper:toggle()");
    EXPECT_EQ(content("p"), "closed");
    then("helper:toggle()");
    EXPECT_EQ(content("p"), "text'x'");
    find("p")->window.dismiss();
    EXPECT_EQ(content("p"), "closed");
    EXPECT_EQ(printed, "now\tfalse\nclose\nnow\ttrue\nopen\nnow\tfalse\nclose\n");
}

TEST_F(Ui, OpenCanBeAFunction) {
    show(R"(
        shared = minnow.state { on = false }
        helper = ui.panel { open = function() return shared.on end,
            on_close = function() print("close") shared.on = false end,
            content = function() return ui.text { "x" } end })");
    EXPECT_EQ(content("panel"), "closed");
    then("shared.on = 1");
    EXPECT_EQ(content("panel"), "text'x'");
    find("panel")->window.dismiss();
    EXPECT_EQ(content("panel"), "closed");
    then("shared.on = true");
    update();
    then("shared.on = false");
    EXPECT_EQ(content("panel"), "closed");
    EXPECT_EQ(printed, "close\nclose\n");
    EXPECT_FALSE(run(globals + std::string("helper:open()"), "later.lua"));
    ASSERT_EQ(problems.size(), 1U);
    EXPECT_NE(problems[0].message.find("it alone decides"), std::string::npos);
}

TEST_F(Ui, WhatIsGoingAwayIsNotMadeAgain) {
    show(R"(
shared = minnow.state { song = { name = "one", width = 10 } }
local function there() return shared.song ~= nil end
local function parts()
    return ui.row { ui.text { shared.song.name }, ui.text { function() return shared.song.name end } }
end
ui.panel { id = "song", open = there, width = function() return shared.song.width end,
           opacity = function() return shared.song.width / 20 end, content = parts }
ui.panel { id = "bar", open = true, content = function()
    return ui.column {
        ui.row { visible = there, ui.text { function() return shared.song.name end },
                 ui.each { items = function() return { shared.song.name } end,
                           function(name) return ui.text { name } end } },
        ui.when { condition = there, parts },
        ui.each { items = function() return there() and { shared.song } or {} end, parts },
    }
end })");
    EXPECT_EQ(content("song"), "row[text'one' text'one']");
    EXPECT_EQ(content("bar"), "column[row[text'one' text'one'] row[text'one' text'one'] "
                              "row[text'one' text'one']]");
    // It fades out with what it had, and may come back before it is gone.
    fading_out = true;
    then("shared.song = nil");
    EXPECT_EQ(content("song"), "row[text'one' text'one']");
    EXPECT_EQ(content("bar"), "column[-row[text'one' text'one']]");
    EXPECT_FALSE(find("song")->window.is_open());
    then("shared.song = { name = 'two', width = 12 }");
    EXPECT_EQ(content("song"), "row[text'two' text'two']");
    EXPECT_TRUE(content("bar").starts_with("column[row[text'two' text'two'] row"));
    const auto &options = std::get<api::PanelOptions>(find("song")->window.options());
    EXPECT_EQ(options.width, (api::Length{.pixels = 12}));
    fading_out = false;
    then("shared.song = nil");
    EXPECT_EQ(content("song"), "closed");
    // While it is closed, nothing follows the song.
    then("shared.song = { name = 'three', width = 14 }");
    EXPECT_EQ(content("song"), "row[text'three' text'three']");
    EXPECT_EQ(options.width, (api::Length{.pixels = 14}));
    EXPECT_EQ(all_problems(), "");
}

TEST_F(Ui, PopupsAppearAtTheElementThatOpenedThem) {
    show(R"(
        helper = ui.popup { id = "menu", content = function() return ui.text { "menu" } end }
        ui.bar { content = function() return ui.row {
            ui.button { "m", id = "m", width = 30, height = 20,
                        on_click = function() helper:toggle() end },
            ui.text { "t", id = "t" } } end }
        ui.popup { id = "fixed", attach_to = "t", content = function() return ui.text { "f" } end })");
    click("m");
    ASSERT_TRUE(find("menu"));
    EXPECT_EQ(find("menu")->window.anchor(), &node("m"));
    click("m");
    EXPECT_FALSE(find("menu"));
    EXPECT_EQ(engine->elements()->find_window("fixed")->anchor(), &node("t"));
    EXPECT_FALSE(run(globals + std::string("helper:open()"), "later.lua"));
    ASSERT_EQ(problems.size(), 1U);
    EXPECT_NE(problems[0].message.find("set 'attach_to'"), std::string::npos)
        << problems[0].message;
}

TEST_F(Ui, ReportsWrongWindowOptions) {
    show(R"(ui.bar { anchor = "top", position = "topp", heigth = 3, ui.text { "x" } }
ui.panel { id = "a", open = true, content = function() return ui.text { "still there" } end,
           on_open = 3, margin = "big", gap = 2, value = 3 }
ui.panel { id = "a", content = {} })");
    EXPECT_EQ(content("a"), "text'still there'");
    std::ranges::sort(problems, {}, [](const Problem &problem) {
        return std::pair(problem.line, problem.message);
    });
    EXPECT_EQ(problem_lines(),
              R"(2:10 Unknown option 'anchor' for ui.bar. Did you mean 'position'?
2:45 Unknown option 'heigth' for ui.bar. Did you mean 'height'?
2:0 ui.bar cannot have elements directly inside. Return them from 'content': content = function() return ui.row { ... } end
2:38 ui.bar: 'position' must be 'top', 'bottom', 'left' or 'right', got 'topp'
4:12 'on_open' must be a function
4:50 Unknown option 'value' for ui.panel. It is for elements, so give it to one in 'content'
4:25 ui.panel: 'margin' must be a number or a list such as { 4, 8 }, got 'big'
5:22 'content' must be a function that returns an element: content = function() return ui.row { ... } end
5:18 there is already a window with the id 'a'
)");
}

// A popup in the content of a bar on two monitors.
TEST_F(Ui, WindowsInContentEndWithIt) {
    monitors = {"DP-1", "DP-2"};
    show(R"(
        shared = minnow.state { on = true }
        ui.bar { content = function() return ui.row { ui.when {
            condition = function() return shared.on end,
            function()
                ui.panel { id = "inner", open = true, content = function() return ui.text { "i" } end }
                return ui.text { "x" }
            end } } end })");
    EXPECT_EQ(content("inner"), "text'i'");
    EXPECT_EQ(content("inner-2"), "text'i'");
    then("shared.on = false");
    EXPECT_EQ(content("inner"), "closed");
    EXPECT_EQ(content("inner-2"), "closed");
    EXPECT_EQ(content("bar"), "row");
    EXPECT_EQ(all_problems(), "");
}

} // namespace
} // namespace minnow::script
