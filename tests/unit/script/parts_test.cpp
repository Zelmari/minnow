#include "script/check.hpp"
#include "stage.hpp"

#include <algorithm>
#include <ctime>
#include <gtest/gtest.h>
#include <ranges>
#include <string>
#include <utility>
#include <vector>

// Texts whose parts have a style of their own. In these tests every letter is 10 wide.
namespace minnow::script {
namespace {

class TextParts : public Stage {
  protected:
    const ui::Value &value(std::string_view id = "t") { return node(id).get(ui::Prop::text); }
    // "a|bold:700|" with a line below links: what each part is and one thing about it.
    std::string parts(std::string_view id = "t") {
        const auto &text = value(id);
        std::string all;
        for (const auto &part : text.parts()) {
            all += std::string(text.text().substr(part.begin, part.end - part.begin));
            all += part.weight ? ":" + std::to_string(static_cast<int>(*part.weight)) : "";
            all += part.italic ? *part.italic ? ":i" : ":no-i" : "";
            all += part.underline ? *part.underline ? ":u" : ":no-u" : "";
            all += part.color ? ":" + std::to_string(part.color->red) : "";
            all += part.link.empty() ? "" : "->" + std::string(part.link);
            all += part.on_click != 0 ? "!" : "";
            all += "|";
        }
        return all;
    }
    void click_letter(int number, std::string_view id = "t") {
        auto &target = node(id);
        const auto box = target.box();
        auto &tree = *target.tree();
        tree.pointer_move({box.x + 10 * static_cast<float>(number) + 5, box.y + 5}, now);
        tree.pointer_button(ui::Button::left, true, {}, now);
        tree.pointer_button(ui::Button::left, false, {}, now);
        update();
    }
    bool show_text(const std::string &options, const std::string &before = "") {
        return show_content(before, "ui.row { align = 'start', ui.text { id = 't', size = 20, " +
                                        options + " } }");
    }
};

TEST_F(TextParts, HaveTheStyleOfTheirTable) {
    show_text(R"("Hello ", { "world", weight = 700, color = "#ff0000" }, 42,
        { "a", { "b", italic = false, weight = 300 }, { "c", underline = true }, italic = true, weight = 500 },
        { text = "d", link = "https://d" })");
    EXPECT_EQ(content(), "row[text#t'Hello world42abcd']");
    EXPECT_EQ(parts(), "world:700:255|a:500:i|b:300:no-i|c:500:i:u|d->https://d|");
    EXPECT_EQ(problem_lines(), "");
}

TEST_F(TextParts, CanBeWrittenInSeveralWays) {
    for (const char *form : {
             R"({ "a", weight = 700 })",
             R"({ { "a", weight = 700 } })",
             R"(text = { { "a", weight = 700 } })",
             R"(text = { "a", weight = 700 })",
             R"(nil, false, { "a", weight = 700 })",
             R"(function() return { "a", weight = 700 } end)",
             R"(function() return { nil, { "a", weight = 700 } } end)",
             R"(text = function() return { { text = "a", weight = 700 } } end)",
             R"({ function() return "a" end, weight = 700 })",
             R"({ "a", weight = function() return 700 end })",
             R"({ function() return { function() return "a" end } end, weight = 700 })",
         }) {
        restart_with_windows();
        show_text(form);
        EXPECT_EQ(content(), "row[text#t'a']") << form;
        EXPECT_EQ(parts(), "a:700|") << form;
        EXPECT_EQ(problem_lines(), "") << form;
    }
}

TEST_F(TextParts, WithoutAStyleAreAPlainText) {
    show_text(R"("a", { "b" }, function() return "c" end, nil, "", false, 1)");
    EXPECT_EQ(content(), "row[text#t'abc1']");
    EXPECT_EQ(value().kind(), ui::Value::Kind::text);
    show_text("nil, nil");
    EXPECT_EQ(problem_lines(), "");
}

TEST_F(TextParts, FollowWhatTheyRead) {
    show_text(R"("n: ", { function() return shared.n end, weight = 700,
                          underline = function() return shared.n > 1 end },
                 function() return shared.list end)",
              "shared = minnow.state { n = 1, list = { { 'x', italic = true } } }");
    EXPECT_EQ(content(), "row[text#t'n: 1x']");
    EXPECT_EQ(parts(), "1:700:no-u|x:i|");
    then("shared.n = 2 shared.list[2] = { 'y', weight = 200 }");
    EXPECT_EQ(content(), "row[text#t'n: 2xy']");
    EXPECT_EQ(parts(), "2:700:u|x:i|y:200|");
    then("shared.list[1].italic = nil shared.list[1].underline = true");
    EXPECT_EQ(parts(), "2:700:u|x:u|y:200|");
    EXPECT_EQ(problem_lines(), "");
}

TEST_F(TextParts, StateInAPlainTableCounts) {
    show_text("shared.list", "shared = minnow.state { list = { { 'x', weight = 700 } } }");
    EXPECT_EQ(content(), "row[text#t'x']");
    then("shared.list[1][1] = 'y'");
    EXPECT_EQ(content(), "row[text#t'y']");
    EXPECT_EQ(parts(), "y:700|");
}

TEST_F(TextParts, RunTheirHandlers) {
    show_text(R"("ab", { "cd", on_click = function(event) print("cd", event.button, event.x) end },
        { "ef", link = "there" }, { "g", link = "x", on_click = function() print("g") end },
        on_link = function(link) print("link", link) end, on_click = function() print("text") end)");
    for (const int letter : {0, 2, 4, 6}) {
        click_letter(letter);
    }
    EXPECT_EQ(printed, "text\ncd\tleft\t25\nlink\tthere\ng\n");
    EXPECT_EQ(all_problems(), "");
}

TEST_F(TextParts, HandlersMayChangeTheText) {
    show_text(R"(function()
        if shared.n == 5 then return "end" end
        return { { shared.n, on_click = function()
            shared.n = shared.n + 1
            print(shared.n)
            if shared.n == 4 then shared.visible = false end
        end } }
    end, visible = function() return shared.visible end)",
              "shared = minnow.state { n = 1, visible = true }");
    click_letter(0);
    click_letter(0);
    EXPECT_EQ(content(), "row[text#t'3']");
    EXPECT_EQ(engine->elements()->part_handlers.size(), 1U);
    click_letter(0);
    EXPECT_EQ(content(), "row[-text#t'3']");
    then("shared.visible = true");
    EXPECT_EQ(content(), "row[text#t'4']");
    click_letter(0);
    EXPECT_EQ(content(), "row[text#t'end']");
    EXPECT_TRUE(engine->elements()->part_handlers.empty());
    click_letter(0);
    EXPECT_EQ(printed, "2\n3\n4\n5\n");
    EXPECT_EQ(all_problems(), "");
}

TEST_F(TextParts, HandlersMayRemoveTheirText) {
    show_content("shared = minnow.state { on = true }", R"(ui.row { align = "start", ui.when {
        condition = function() return shared.on end,
        function() return ui.text { id = "t", size = 20, function()
            return { { "x", on_click = function() shared.on = false ui.find("t"):focus()
                                                 print("gone") end } } end } end } })");
    click_letter(0);
    EXPECT_EQ(content(), "row");
    EXPECT_EQ(printed, "gone\n");
    EXPECT_TRUE(engine->elements()->part_handlers.empty());
    EXPECT_EQ(all_problems(), "");
}

TEST_F(TextParts, NewHandlersDrawNothing) {
    show_text("function() shared.n = shared.n return { { 'x', on_click = function() end } } end",
              "shared = { n = 1 }");
    show_text("function() made = minnow.state and shared.n return { { 'x', on_click = "
              "function() print(made) end } } end",
              "shared = minnow.state { n = 1 }");
    update();
    const int before = text_engine.layouts;
    then("shared.n = 2");
    update();
    EXPECT_EQ(text_engine.layouts, before);
}

TEST_F(TextParts, LinksHaveTheStyleFromTheConfig) {
    show_text(R"({ "a", link = "x" }, link_style = { color = "#00ff00", underline = true })",
              R"(ui.defaults { all = { link_style = { color = "#ff0000", italic = true } } })");
    update();
    ASSERT_EQ(text_engine.last_spans.size(), 1U);
    EXPECT_EQ(text_engine.last_spans[0].color, (paint::Color{0, 255, 0, 255}));
    EXPECT_TRUE(text_engine.last_spans[0].style.underline);
    EXPECT_FALSE(text_engine.last_spans[0].style.italic);
    restart_with_windows();
    show_text(R"({ "a", link = "x" })",
              R"(shared = minnow.state { on = true }
                 ui.defaults { text = { link_style = function() return { italic = shared.on } end } })");
    update();
    EXPECT_TRUE(text_engine.last_spans.at(0).style.italic);
    then("shared.on = false");
    update();
    EXPECT_FALSE(text_engine.last_spans.at(0).style.italic);
    EXPECT_EQ(problem_lines(), "");
}

TEST_F(TextParts, WorkInButtonsButNotInEntries) {
    show_content("", R"(ui.column { align = "start",
        ui.button { id = "t", size = 20, text = { "a", { "b", link = "x" } },
                    on_link = function(link) print(link) end },
        ui.entry { text = { "a" } } })");
    click_letter(1);
    EXPECT_EQ(printed, "x\n");
    EXPECT_EQ(problem_lines(), "6:20 ui.entry: 'text' must be a string, got a table\n");
}

TEST_F(TextParts, MistakesNameThePart) {
    show_text(R"("ok",
        { "world", color = "red" },
        { "x", { "inner", size = "large" }, bold = true },
        { "y", wrap = true, url = "z" },
        { "z", on_click = 5, link = 5 },
        minnow.state,
        function() return { "q", { "r", weight = "bold" } } end,
        { 1, weight = 5 },
        color = "#ffffff")");
    EXPECT_EQ(content(), "row[text#t'okworldxinneryzqr1']");
    std::vector<std::string> messages;
    for (const auto &problem : problems) {
        messages.push_back(std::to_string(problem.line) + " " + problem.message);
    }
    std::ranges::sort(messages); // the order in a table is not fixed
    const std::vector<std::string> expected{
        "3 minnow.state needs a table with values, such as minnow.state { open = false }",
        "3 ui.text: part 3.2 ('inner'): 'size' must be a number, got 'large'",
        "4 ui.text: part 2 ('world'): 'color' must be written like \"#ff8800\", got 'red'. "
        "Did you mean '#ff0000'?",
        "5 ui.text: part 3 ('x'): a part has no option 'bold'. Did you mean 'weight'?",
        "6 ui.text: part 4 ('y'): 'wrap' is for the whole text. Move it out of the part",
        "6 ui.text: part 4 ('y'): a part has no option 'url'. Did you mean 'link'?",
        "7 ui.text: part 5 ('z'): 'link' must be a string, got 5",
        "7 ui.text: part 5 ('z'): 'on_click' must be a function, got 5",
        "9 ui.text: part 7.2 ('r'): 'weight' must be a number, got 'bold'",
    };
    EXPECT_EQ(messages, expected);
}

TEST_F(TextParts, MistakesInElementsAreClear) {
    show_text("'a', ui.icon { name = 'x' }");
    update();
    EXPECT_EQ(problem_lines(), "3:0 ui.text cannot have an element inside\n");
    problems.clear();
    show_text("'a', link_style = { colour = '#ffffff' }");
    update();
    ASSERT_EQ(problems.size(), 1U);
    EXPECT_EQ(problems[0].message,
              "ui.text: 'link_style' has an unknown option 'colour'. Did you mean 'color'?");
    problems.clear();
    show_text("'a', link_style = { color = 'red' }");
    show_text("'a', link_style = 'blue'");
    update();
    ASSERT_EQ(problems.size(), 2U);
    EXPECT_EQ(problems[0].message,
              "ui.text: 'link_style' has a wrong 'color', which must be written like \"#ff8800\", "
              "got 'red'. Did you mean '#ff0000'?");
    EXPECT_EQ(problems[1].message, "ui.text: 'link_style' must be a table such as "
                                   "{ underline = true }, got 'blue'");
}

TEST_F(TextParts, HaveLimits) {
    const std::vector<std::pair<std::string, std::string>> hostile{
        {"local t = { 'x', weight = 700 } t[2] = t t[3] = t made = t", "too deeply"},
        {"local t = { 'x', weight = 700 } t[2] = t made = function() return t end", "too deeply"},
        {"function made() return { made } end", "too deeply"},
        {"local t = { 'x' } for i = 1, 40 do t = { t, t } end made = t", "too deeply"},
        {"local t = { 'x' } for i = 1, 18 do t = { t, t, t } end made = t", "too many parts"},
        {"made = {} for i = 1, 20000 do made[i] = { 'x', weight = 700 } end",
         "more than 10000 parts"},
        {"made = {} for i = 1, 200000 do made[i] = 'x' end", "too many parts"},
        {"local s = ('x'):rep(100000) made = {} for i = 1, 20 do made[i] = s end",
         "longer than 1 MiB"},
        {"local s = ('x'):rep(100000) made = {} for i = 1, 20 do made[i] = { 'x', link = s } end",
         "links in this text are longer"},
        {"made = {} for i = 1, 10000 do made[i] = function() while true do end end end",
         "this ran for more than"},
        {"made = {} for i = 1, 10000 do made[i] = function() for i = 1, 100000 do end end end",
         "this ran for more than"},
        {"local function f() return { f, f } end made = f", "too deeply"},
    };
    for (const auto &[text, expected] : hostile) {
        restart_with_windows({.time_limit = std::chrono::milliseconds(200)});
        const auto begin = std::clock();
        show_text("text = made", text);
        update();
        EXPECT_LT(std::clock() - begin, 20 * CLOCKS_PER_SEC) << text;
        ASSERT_FALSE(problems.empty()) << text;
        EXPECT_TRUE(problems[0].message.contains(expected)) << text << "\n" << problem_lines();
        // On a slow computer, the limit for the whole window can be reached as well.
        for (const auto &other : problems | std::views::drop(1)) {
            EXPECT_TRUE(other.message.contains("took too long")) << text << "\n" << problem_lines();
        }
    }
}

TEST_F(TextParts, TakeBrokenText) {
    show_text(R"({ "\xc3", weight = 700 }, { "\xa9\0\xff", link = "\xff\0a" }, "\u{202e}abc")");
    EXPECT_EQ(value().text(), std::string_view("\xc3\xa9\0\xff\u202e"
                                               "abc",
                                               10));
    ASSERT_EQ(value().parts().size(), 2U);
    EXPECT_EQ(value().parts()[1].link, std::string_view("\xff\0a", 3));
    EXPECT_EQ(problem_lines(), "");
}

TEST_F(TextParts, AFunctionMayChangeTheTableItIsIn) {
    show_text("text = made", R"(made = { "a" }
        made.weight = function() for i = 1, 100 do made["x" .. i] = i made[i + 5] = "b" end return 700 end
        made.italic = function() made.italic = nil return true end)");
    EXPECT_EQ(parts(), "a:700:i|");
    EXPECT_EQ(problem_lines(), "");
}

TEST_F(TextParts, MemoryMayRunOut) {
    refuse_each_allocation([&] { restart_with_windows(); },
                           [&] {
                               show_text(R"({ "a", weight = 700, on_click = function() end },
                { function() return { "b", link = "x" .. "y" } end, italic = function() return true end })");
                               update();
                               shown.clear();
                           });
}

TEST(TextPartsCheck, FindsMistakesInParts) {
    auto loop = Loop::create().value();
    const Reactor reactor(*loop);
    const auto result = check_text(*loop, R"(local ui = require("minnow.ui")
local notifications = require("minnow.notifications")
ui.bar { content = function() return ui.column {
    ui.text { { "a", on_click = function() local x x.y = 1 end } },
    ui.text { function() return { { "b", on_click = function() local z z.y = 1 end } } end },
    ui.text { { "c", link = "d" }, on_link = function(link) print(link:sub(1, 8)) error(link) end },
    ui.each { items = function() return notifications.all end, key = "id", function(n)
        return ui.text { function() return n.body_parts end, link_style = { underline = true },
                         on_link = function(link) print(link) end } end },
} end })",
                                   {}, test_modules());
    std::string all;
    for (const auto &problem : result.problems) {
        all += std::to_string(problem.line) + " " + problem.message + "\n";
    }
    EXPECT_EQ(all, "4 attempt to index a nil value (local 'x')\n"
                   "5 attempt to index a nil value (local 'z')\n"
                   "6 https://example.org\n");
}

} // namespace
} // namespace minnow::script
