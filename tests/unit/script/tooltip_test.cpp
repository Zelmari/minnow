#include "stage.hpp"

#include <gtest/gtest.h>

namespace minnow::script {
namespace {

using ui::Prop;

constexpr paint::Color red{255, 0, 0, 255};
constexpr paint::Color green{0, 255, 0, 255};

class TooltipTest : public Stage {
  protected:
    // What the tooltip of an element shows. It is kept up to date until the next one.
    std::string tooltip(std::string_view id) {
        content_.reset();
        box_.reset();
        const auto &element = node(id);
        box_ = std::make_unique<Box>(context);
        element.style_tooltip(box_->tree.root());
        box_->tree.use(element.tree()->defaults(), ui::Surface::tooltip);
        content_ =
            engine->elements()->fill_tooltip(element.get(Prop::tooltip).index(), box_->tree.root());
        return outline();
    }
    std::string outline() {
        Reactor::run_effects();
        return Stage::outline(box_->tree.root());
    }
    ui::Node &box() { return box_->tree.root(); }
    void TearDown() override {
        content_.reset();
        box_.reset();
        Stage::TearDown();
    }

  private:
    struct Box final : ui::Host {
        explicit Box(ui::Context &context) : tree(context, *this) {}
        void request_frame() override {}
        void wake_at(std::optional<ui::Time> /*time*/) override {}
        bool handle(ui::Node & /*node*/, std::uint32_t /*callback*/,
                    const ui::Event & /*event*/) override {
            return false;
        }
        ui::Tree tree;
    };
    std::unique_ptr<Box> box_;
    std::unique_ptr<Content> content_;
};

TEST_F(TooltipTest, AreATextOrWhatAFunctionReturns) {
    ASSERT_TRUE(show_content(R"(
        shared = minnow.state { level = 5, runs = 0 })",
                             R"(ui.row {
            ui.box { id = "text", tooltip = "words" },
            ui.box { id = "level", tooltip = function()
              return shared.level and "at " .. shared.level end },
            ui.box { id = "rich", tooltip = function()
              return ui.row { ui.icon { name = "go-home" }, ui.text { "Home" } } end },
            ui.box { id = "wrong", tooltip = function() return {} end },
        })"))
        << all_problems();
    EXPECT_EQ(node("text").get(Prop::tooltip).text(), "words");
    EXPECT_EQ(tooltip("level"), "column[text'at 5']");
    then("shared.level = 6");
    EXPECT_EQ(outline(), "column[text'at 6']");
    then("shared.level = nil");
    EXPECT_EQ(outline(), "column");
    then("shared.level = ''");
    EXPECT_EQ(tooltip("rich"), "column[row[icon text'Home']]");
    EXPECT_EQ(all_problems(), "");
    EXPECT_EQ(tooltip("wrong"), "column");
    EXPECT_NE(all_problems().find("the function must return one element, got a table"),
              std::string::npos)
        << all_problems();
}

TEST_F(TooltipTest, LookAsTheConfigSays) {
    ASSERT_TRUE(show_content(R"(
        ui.defaults {
          tooltip = { background = "#ff0000", max_lines = 2, wrap = false, delay = 2 },
          button = { tooltip_style = { radius = 9 } },
        })",
                             R"(ui.row {
            ui.box { id = "plain", tooltip = function() return "a" end },
            ui.button { id = "own", tooltip = function() return "a" end, tooltip_delay = 0.1,
                        tooltip_style = { background = "#00ff00", max_lines = 7, padding = 1 } },
        })"))
        << all_problems();
    EXPECT_EQ(node("plain").get(Prop::tooltip_delay).number(), 2);
    EXPECT_FLOAT_EQ(node("own").get(Prop::tooltip_delay).number(), 0.1F);
    tooltip("plain");
    EXPECT_EQ(box().get(Prop::background).color(), red);
    EXPECT_EQ(box().get(Prop::radius).number(), 6); // what Minnow does
    EXPECT_EQ(box().child(0)->get(Prop::max_lines).number(), 2);
    EXPECT_FALSE(box().child(0)->get(Prop::wrap).boolean());
    tooltip("own");
    EXPECT_EQ(box().get(Prop::background).color(), green);
    EXPECT_EQ(box().get(Prop::radius).number(), 9);
    EXPECT_EQ(box().get(Prop::padding).number(), 1);
    EXPECT_EQ(box().child(0)->get(Prop::max_lines).number(), 7);
    EXPECT_EQ(all_problems(), "");
}

TEST_F(TooltipTest, ComplainAboutStylesThatDoNothing) {
    show_content("", "ui.box { tooltip_style = { gap = 3, on_click = print, colour = 5 } }");
    update();
    const auto text = all_problems();
    EXPECT_NE(text.find("'on_click' has no effect on a tooltip"), std::string::npos) << text;
    EXPECT_NE(text.find("Unknown option 'colour' for ui.box. Did you mean 'color'?"),
              std::string::npos)
        << text;
    EXPECT_EQ(text.find("gap"), std::string::npos) << text;
}

TEST_F(TooltipTest, StayWhenTheirElementIsGone) {
    ASSERT_TRUE(show_content("shared = minnow.state { here = true, text = 'a' }", R"(ui.row {
            ui.when { condition = function() return shared.here end,
              function() return ui.box { id = "box", tooltip = function() return shared.text end } end },
        })"))
        << all_problems();
    EXPECT_EQ(tooltip("box"), "column[text'a']");
    then("shared.here = false");
    update();
    then("shared.text = 'b'");
    EXPECT_EQ(outline(), "column[text'b']");
    engine.reset(); // the config ends before the window is closed
    EXPECT_EQ(outline(), "column[text'b']");
}

} // namespace
} // namespace minnow::script
