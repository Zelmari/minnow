#include "stage.hpp"

#include <gtest/gtest.h>

namespace minnow::script {
namespace {

using ui::Prop;

class DefaultsTest : public Stage {
  protected:
    float number(std::string_view id, Prop prop) { return node(id).get(prop).number(); }
    paint::Color color(std::string_view id, Prop prop) { return node(id).get(prop).color(); }
};

constexpr paint::Color red{255, 0, 0, 255};
constexpr paint::Color green{0, 255, 0, 255};

TEST_F(DefaultsTest, CountForWhatAnElementDoesNotSay) {
    ASSERT_TRUE(show_content(R"(
        ui.defaults {
          all = { radius = 3 },
          text = { size = 20 },
          button = { padding = { 1, 2 }, hover = { background = "#ff0000" } },
          panel = { color = "#00ff00" },
        })",
                             R"(ui.row {
            ui.text { "a", id = "plain" },
            ui.text { "b", id = "own", size = 9, style = { radius = 4 } },
            ui.button { "c", id = "button" },
        })"))
        << all_problems();
    EXPECT_EQ(number("plain", Prop::size), 20);
    EXPECT_EQ(number("plain", Prop::radius), 3);
    EXPECT_EQ(color("plain", Prop::color), green);
    EXPECT_EQ(number("own", Prop::size), 9);
    EXPECT_EQ(number("own", Prop::radius), 4);
    EXPECT_EQ(node("button").get(Prop::padding).edges().left, 2);
    EXPECT_FALSE(node("button").get(Prop::background));
    click("button");
    EXPECT_EQ(color("button", Prop::background), red);
    EXPECT_EQ(all_problems(), "");
}

TEST_F(DefaultsTest, CanBeFunctionsAndCanBeAddedTo) {
    ASSERT_TRUE(show_content(R"(
        shared = minnow.state { size = 10, runs = 0 }
        ui.defaults { text = { size = function() return shared.size end, weight = 300 } }
        ui.defaults { text = { weight = 600 }, box = { radius = function() return shared.size end } })",
                             R"(ui.row { ui.text { "a", id = "text" }, ui.box { id = "box" } })"))
        << all_problems();
    EXPECT_EQ(number("text", Prop::size), 10);
    EXPECT_EQ(number("text", Prop::weight), 600);
    EXPECT_EQ(number("box", Prop::radius), 10);
    then("shared.size = 15");
    EXPECT_EQ(number("text", Prop::size), 15);
    EXPECT_EQ(number("box", Prop::radius), 15);
    // A new value takes the place of the function.
    then("ui.defaults { text = { size = 30 } }");
    EXPECT_EQ(number("text", Prop::size), 30);
    then("shared.size = 16");
    EXPECT_EQ(number("text", Prop::size), 30);
    EXPECT_EQ(number("box", Prop::radius), 16);
    // nil goes back to what Minnow does.
    then("ui.defaults { text = { size = function() return nil end } }");
    EXPECT_EQ(number("text", Prop::size), 13);
    EXPECT_EQ(all_problems(), "");
}

TEST_F(DefaultsTest, WindowsHaveTheirOwnOptions) {
    ASSERT_TRUE(show(R"(
        shared = minnow.state { side = "left" }
        ui.panel { id = "early", open = true, content = function() return ui.row {} end }
        ui.defaults {
          panel = { position = function() return shared.side end, margin = 7, background = "#ff0000" },
          bar = { height = 50, position = "bottom" },
        }
        ui.panel { id = "late", open = true, margin = 9, content = function() return ui.row {} end }
        ui.bar { id = "bar", content = function() return ui.row {} end }
    )")) << all_problems();
    update();
    const auto panel = [&](std::string_view id) {
        return std::get<api::PanelOptions>(engine->elements()->find_window(id)->options());
    };
    EXPECT_EQ(panel("early").position, api::PanelPosition::left);
    EXPECT_EQ(panel("early").margin.top, 7);
    EXPECT_EQ(panel("late").margin.top, 9);
    const auto &bar = std::get<api::BarOptions>(engine->elements()->find_window("bar")->options());
    EXPECT_EQ(bar.height, 50);
    EXPECT_EQ(bar.position, api::BarPosition::bottom);
    EXPECT_EQ(find("late")->tree.root().get(Prop::background).color(), red);
    log.clear();
    then("shared.side = 'right'");
    update();
    EXPECT_EQ(panel("late").position, api::PanelPosition::right);
    EXPECT_NE(log.find("~late"), std::string::npos) << log;
    then("ui.defaults { panel = { margin = 1 } }");
    update();
    EXPECT_EQ(panel("early").margin.top, 1);
    EXPECT_EQ(panel("early").position, api::PanelPosition::right);
    EXPECT_EQ(panel("late").margin.top, 9);
    EXPECT_EQ(all_problems(), "");
}

TEST_F(DefaultsTest, ReachAClosedWindowWhenItOpens) {
    ASSERT_TRUE(show(R"(
        shared = minnow.state { side = "left", open = true }
        ui.panel { id = "menu", open = function() return shared.open end,
          position = function() return shared.side end,
          content = function() return ui.row {} end }
    )")) << all_problems();
    update();
    const auto options = [&] {
        return std::get<api::PanelOptions>(engine->elements()->find_window("menu")->options());
    };
    // It may still be fading out, so it stays where it is.
    then("shared.open = false; ui.defaults { panel = { margin = 7 } }");
    update();
    EXPECT_EQ(options().position, api::PanelPosition::left);
    EXPECT_EQ(options().margin.top, 0);
    then("shared.open = true; shared.side = 'right'");
    update();
    EXPECT_EQ(options().position, api::PanelPosition::right);
    EXPECT_EQ(options().margin.top, 7);
    EXPECT_EQ(all_problems(), "");
}

TEST_F(DefaultsTest, SayHowTheGraphicsCardIsUsed) {
    ASSERT_TRUE(
        show_content(R"(
        shared = minnow.state { blur = 0 }
        ui.defaults {
          gpu = { enabled = false, unload_after = 5, shader_size = 99 },
          box = { blur = function() return shared.blur end },
        })",
                     R"(ui.row { ui.box { id = "box" }, ui.box { id = "own", blur = 2 } })"))
        << all_problems();
    const auto &settings = engine->elements()->settings_for_gpu();
    EXPECT_FALSE(settings.enabled);
    EXPECT_EQ(settings.unload_after, 5);
    EXPECT_EQ(settings.shader_size, 99);
    EXPECT_EQ(settings.resets, 3);
    ui::Tree &tree = *node("box").tree();
    update();
    EXPECT_FALSE(tree.needs_gpu());
    then("ui.defaults { gpu = { enabled = true } }");
    update();
    EXPECT_TRUE(tree.needs_gpu());
    then("shared.blur = 3");
    update();
    EXPECT_EQ(number("box", Prop::blur), 3);
    ASSERT_EQ(tree.gpu_reasons().size(), 2U);
    EXPECT_EQ(explain(tree.gpu_reasons()),
              "blur inside a window (config.lua:8) and blur inside a window (config.lua:4)");
    EXPECT_EQ(all_problems(), "");
    then("ui.defaults { gpu = { resets = 0 } }");
    EXPECT_TRUE(all_problems().contains("'gpu' has a wrong 'resets', which must be from 1 to 1000"))
        << all_problems();
    then("ui.defaults { window_pictures = { memory = 5, patience = 0.5 } }");
    EXPECT_EQ(engine->elements()->defaults()->parts.window_pictures,
              (WindowPictureSettings{.memory = 5, .at_once = 4, .patience = 0.5F}));
    then("ui.defaults { window_pictures = { at_once = 0 } }");
    EXPECT_TRUE(all_problems().contains("a wrong 'at_once', which must be from 1 to 100"))
        << all_problems();
    then("ui.defaults { gpu = { enable = false } }");
    EXPECT_TRUE(all_problems().contains("'gpu' has an unknown entry 'enable'. Did you mean "
                                        "'enabled'?"))
        << all_problems();
}

TEST_F(DefaultsTest, PartsOfValues) {
    ASSERT_TRUE(show_content(R"(
        ui.defaults {
          shadow = { color = "#ff0000", blur = 5 },
          gradient = { angle = 90 },
          change = { easing = "linear", delay = 1 },
        })",
                             R"(ui.box { id = "box", shadow = { y = 2 },
              background = { "#000000", "#ffffff" }, transition = { opacity = 0.5 } })"))
        << all_problems();
    const auto shadow = node("box").get(Prop::shadow).shadows()[0];
    EXPECT_EQ(shadow.color, red);
    EXPECT_EQ(shadow.blur, 5);
    EXPECT_EQ(shadow.y, 2);
    EXPECT_EQ(node("box").get(Prop::background).fill().angle, 90);
    const auto transition = node("box").get(Prop::transition).transitions()[0];
    EXPECT_EQ(transition.delay, 1);
    EXPECT_EQ(transition.easing, ui::easing::linear);
}

TEST_F(DefaultsTest, PartsCountForEverythingInTheSameCall) {
    // Lua gives the entries of a table in another order each time.
    for (int i = 0; i < 20; ++i) {
        restart_with_windows();
        ASSERT_TRUE(show_content(R"(
            ui.defaults {
              shadow = { color = "#ff0000" }, gradient = { angle = 90 }, change = { delay = 1 },
              box = { shadow = { y = 2 }, background = { "#000000", "#ffffff" },
                      transition = { opacity = 0.5 } },
            })",
                                 "ui.box { id = 'box' }"))
            << all_problems();
        const auto &box = node("box");
        ASSERT_EQ(box.get(Prop::shadow).shadows()[0].color, red);
        ASSERT_EQ(box.get(Prop::background).fill().angle, 90);
        ASSERT_EQ(box.get(Prop::transition).transitions()[0].delay, 1);
    }
}

TEST_F(DefaultsTest, AnglesAreForTheirKindOfGradient) {
    const auto angles =
        [this](const std::string &gradient) {
            restart_with_windows();
            EXPECT_TRUE(show_content("ui.defaults { gradient = " + gradient + " }", R"(ui.row {
            ui.box { id = "plain", background = { "#000000", "#ffffff" } },
            ui.box { id = "linear", background = { "#000000", "#ffffff", kind = "linear" } },
            ui.box { id = "conic", background = { "#000000", "#ffffff", kind = "conic" } },
        })")) << all_problems();
            std::vector<float> result;
            for (const char *id : {"plain", "linear", "conic"}) {
                result.push_back(node(id).get(Prop::background).fill().angle);
            }
            return result;
        };
    using Angles = std::vector<float>;
    EXPECT_EQ(angles("{}"), (Angles{180, 180, 0}));
    EXPECT_EQ(angles("{ angle = 90 }"), (Angles{90, 90, 0}));
    EXPECT_EQ(angles("{ kind = 'conic' }"), (Angles{0, 180, 0}));
    EXPECT_EQ(angles("{ kind = 'conic', angle = 90 }"), (Angles{90, 180, 90}));
}

TEST_F(DefaultsTest, ShadowsHaveLimits) {
    ASSERT_TRUE(show(R"(
        ui.defaults { shadow = { blur = -5 } }
        ui.defaults { shadow = { x = 1e9 } }
        ui.defaults { box = { shadow = { spread = -1e300 } } })"));
    for (const std::string_view expected : {
             "'shadow' has a wrong 'blur', which must be from 0 to 1000",
             "'shadow' has a wrong 'x', which must be from -1000 to 1000",
             "'shadow' of 'box' has a wrong 'spread', which must be from -1000 to 1000",
         }) {
        EXPECT_NE(all_problems().find(expected), std::string::npos) << expected << "\nis not in\n"
                                                                    << all_problems();
    }
    // What a function works out may miss them by a little.
    restart_with_windows();
    ASSERT_TRUE(show_content("ui.defaults { shadow = { y = 2 } }", R"(ui.box { id = "box",
        shadow = function() return { blur = -0.1, x = 1e300 } end })"))
        << all_problems();
    const auto shadows = node("box").get(Prop::shadow).shadows();
    ASSERT_EQ(shadows.size(), 1U);
    EXPECT_EQ(shadows[0].blur, 0);
    EXPECT_EQ(shadows[0].x, 1000);
    EXPECT_EQ(shadows[0].y, 2);
    EXPECT_EQ(all_problems(), "");
}

TEST_F(DefaultsTest, SayWhatIsWrong) {
    ASSERT_TRUE(show(R"(
        ui.defaults {
          buton = {}, text = { sise = 3, color = "red", text = "x", gap = 4 }, row = 5,
          all = { corner_radius = 1, hover = { on_click = print } },
          bar = { positon = "top", position = "middle", id = "x" },
          tooltip = { delai = 3, side = "up", gap = 2, pressed = {} },
          button = { hover = 5, 7 }, shadow = { colour = "#000000" },
          change = { delay = 100 }, list = { count = 3 },
        })"));
    const auto text = all_problems();
    for (const std::string_view expected : {
             "ui.defaults knows no element or window called 'buton'. Did you mean 'button'?",
             "'text' has no option 'sise'. Did you mean 'size'?",
             "'color' of 'text' must be written like \"#ff8800\", got 'red'",
             "'text' is for one element or window alone, so it has no default",
             "'text' has no option 'gap'",
             "'row' must be a table with options, got 5",
             "'all' has no option 'corner_radius'. Did you mean 'radius'?",
             "'on_click' is for one element or window alone, so it has no default",
             "'bar' has no option 'positon'. Did you mean 'position'?",
             "'position' must be 'top', 'bottom', 'left' or 'right', got 'middle'",
             "'id' is for one element or window alone, so it has no default",
             "'tooltip' has no option 'delai'. Did you mean 'delay'?",
             "'side' of 'tooltip' must be 'auto', 'top', 'bottom', 'left' or 'right', got 'up'",
             "'tooltip' has no option 'pressed'",
             "'hover' of 'button' must be a table with options, got 5",
             "'button' has an entry without a name",
             "'shadow' has an unknown entry 'colour'. Did you mean 'color'?",
             "'change' has a wrong 'delay', which must be from 0 to 60 seconds",
             "'list' has no option 'count'",
         }) {
        EXPECT_NE(text.find(expected), std::string::npos) << expected << "\nis not in\n" << text;
    }
    std::size_t count = 0;
    for (auto at = text.find("error:"); at != std::string::npos; at = text.find("error:", at + 1)) {
        ++count;
    }
    EXPECT_EQ(count, 19U) << text;
}

TEST_F(DefaultsTest, AreForTheTopOfAConfig) {
    show_content("", "(function() ui.defaults { text = { size = 3 } } return ui.row {} end)()");
    update();
    EXPECT_NE(all_problems().find("cannot be used while 'content' runs"), std::string::npos)
        << all_problems();
    restart_with_windows();
    show_content("",
                 "ui.text { size = function() ui.defaults { text = { size = 3 } } return 4 end }");
    update();
    EXPECT_NE(all_problems().find("may only read"), std::string::npos) << all_problems();
    restart_with_windows();
    show("ui.defaults(5)");
    EXPECT_NE(all_problems().find("ui.defaults needs a table"), std::string::npos);
}

TEST_F(DefaultsTest, StartAgainWithTheNextConfig) {
    ASSERT_TRUE(show_content("ui.defaults { text = { size = 40 } }", "ui.text { 'a', id = 'a' }"));
    EXPECT_EQ(number("a", Prop::size), 40);
    restart_with_windows();
    ASSERT_TRUE(show_content("", "ui.text { 'a', id = 'a' }"));
    EXPECT_EQ(number("a", Prop::size), 13);
}

} // namespace
} // namespace minnow::script
