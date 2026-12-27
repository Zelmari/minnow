#include "support.hpp"

#include "ui/defaults.hpp"

#include <gtest/gtest.h>

#include <algorithm>
#include <cmath>
#include <memory>
#include <string>
#include <string_view>
#include <utility>

namespace minnow::ui {
namespace {

using namespace test;
using Group = Defaults::Group;

constexpr paint::Color red{255, 0, 0, 255};
constexpr paint::Color green{0, 255, 0, 255};
constexpr paint::Color blue{0, 0, 255, 255};

struct WithDefaults : testing::Test {
    // Uses what is in defaults from now on.
    void use(std::optional<Surface> surface = Surface::bar) {
        window.tree.use(std::make_shared<Defaults>(defaults), surface);
    }
    // Whether this text was shaped since the last question.
    bool shaped(std::string_view text) {
        return std::ranges::contains(std::exchange(window.text.seen, {}), text);
    }
    Window window{200, 100};
    Defaults defaults;
};

TEST_F(WithDefaults, TheNearestOneCounts) {
    Node *row = window.add(Type::row);
    Node *text = window.add(Type::text, row);
    const auto size = [&] { return text->get(Prop::size).number(); };
    EXPECT_EQ(size(), 13); // Minnow's own
    ASSERT_TRUE(defaults.set(Group::all(), Prop::size, px(20)));
    use();
    EXPECT_EQ(size(), 20);
    ASSERT_TRUE(defaults.set(Surface::bar, Prop::size, px(21)));
    use();
    EXPECT_EQ(size(), 21);
    use(Surface::panel); // another kind of window
    EXPECT_EQ(size(), 20);
    use();
    ASSERT_TRUE(defaults.set(Type::row, Prop::size, px(22)));
    use();
    EXPECT_EQ(size(), 22);
    ASSERT_TRUE(defaults.set(Type::text, Prop::size, px(23)));
    use();
    EXPECT_EQ(size(), 23);
    // What an element says beats every default, also for what is inside of it.
    window.tree.root().set(Prop::size, px(24));
    EXPECT_EQ(size(), 24);
    row->set(Prop::size, px(25));
    EXPECT_EQ(size(), 25);
    text->set(Prop::size, px(26));
    EXPECT_EQ(size(), 26);
    text->unset(Prop::size);
    row->unset(Prop::size);
    window.tree.root().unset(Prop::size);
    EXPECT_EQ(size(), 23);
    ASSERT_TRUE(defaults.set(Type::text, Prop::size, {}));
    use();
    EXPECT_EQ(size(), 22);
    window.tree.use(nullptr, Surface::bar);
    EXPECT_EQ(size(), 13);
}

TEST_F(WithDefaults, TooltipsAndTheMessageKeepColorsThatGoTogether) {
    Node *text = window.add(Type::text);
    Node *button = window.add(Type::button);
    Node *inside = window.add(Type::text, button);
    for (const Group group : {Group::all(), Group(Type::text)}) {
        defaults.set(group, Prop::color, Value::color(red));
        defaults.set(group, Prop::background, Value::color(red));
        defaults.set(group, Prop::size, px(20));
    }
    defaults.set(Type::button, Prop::color, Value::color(blue));
    for (const Surface surface : {Surface::tooltip, Surface::mistakes}) {
        SCOPED_TRACE(name(surface));
        use(surface);
        const auto &root = window.tree.root();
        EXPECT_EQ(root.get(Prop::background).color(),
                  initial_value(surface, Prop::background).color());
        EXPECT_EQ(text->get(Prop::color).color(), initial_value(surface, Prop::color).color());
        EXPECT_FALSE(text->get(Prop::background));
        EXPECT_FALSE(button->get(Prop::background));
        EXPECT_EQ(inside->get(Prop::color).color(), blue);
        EXPECT_EQ(text->get(Prop::size).number(), 20) << "only colors have to go together";
        // Their own tables count, and so does what an element says.
        const auto before = defaults;
        defaults.set(surface, Prop::color, Value::color(green));
        use(surface);
        EXPECT_EQ(text->get(Prop::color).color(), green);
        text->set(Prop::color, Value::color(blue));
        EXPECT_EQ(text->get(Prop::color).color(), blue);
        text->unset(Prop::color);
        defaults = before;
    }
    use(Surface::bar);
    EXPECT_EQ(text->get(Prop::color).color(), red);
    EXPECT_EQ(text->get(Prop::background).color(), red);
}

TEST_F(WithDefaults, StatesCountAsIfTheElementSaidThem) {
    Node *button = window.add(Type::button);
    button->set(Prop::width, px(50));
    button->set(Prop::height, px(50));
    window.tree.root().set(Prop::color, Value::color(red));
    defaults.set(Type::button, Prop::color, Value::color(green), State::hover);
    defaults.set(Group::all(), Prop::radius, px(9), State::hover);
    defaults.set(Group::all(), Prop::color, Value::color(blue), State::pressed);
    use();
    window.frame();
    EXPECT_EQ(button->get(Prop::color).color(), red);
    window.move(10, 10);
    EXPECT_EQ(button->get(Prop::color).color(), green);
    EXPECT_EQ(button->get(Prop::radius).number(), 9);
    window.frame();
    window.check_picture();
    // The later state counts, whichever group it is from.
    window.button(true);
    EXPECT_EQ(button->get(Prop::color).color(), blue);
    window.button(false);
    button->set(Prop::color, Value::color(red), State::hover);
    EXPECT_EQ(button->get(Prop::color).color(), red);
}

TEST_F(WithDefaults, StatesMakeAnElementReact) {
    Node *box = window.add(Type::box);
    box->set(Prop::width, px(50));
    box->set(Prop::height, px(50));
    window.frame();
    EXPECT_EQ(window.tree.hit({10, 10}), nullptr);
    defaults.set(Type::box, Prop::background, Value::color(red), State::hover);
    use();
    window.frame();
    EXPECT_EQ(window.tree.hit({10, 10}), box);
    window.move(10, 10);
    EXPECT_EQ(box->get(Prop::background).color(), red);
    // Also for those that come later.
    Node *late = window.add(Type::box);
    late->set(Prop::width, px(50));
    late->set(Prop::height, px(20));
    window.frame();
    EXPECT_EQ(window.tree.hit({10, 60}), late);
}

TEST_F(WithDefaults, AreForWhatAConfigMakes) {
    // The root is a column, and so are the rows of a list, but no config wrote them.
    Node *list = window.add(Type::list);
    list->set(Prop::grow, px(1));
    list->set(Prop::count, px(2));
    window.fill = [&](Node &, std::size_t, Node &row) {
        row.append(window.context.create(Type::column));
    };
    list->set(Prop::on_row, window.note());
    defaults.set(Type::column, Prop::padding, px(5));
    defaults.set(Group::all(), Prop::padding_left, px(3));
    use();
    window.frame();
    EXPECT_EQ(window.tree.root().get(Prop::padding).number(), 0);
    EXPECT_FALSE(window.tree.root().get(Prop::padding_left));
    ASSERT_EQ(list->child_count(), 2U);
    EXPECT_EQ(list->child(0)->get(Prop::padding).number(), 0);
    EXPECT_EQ(list->child(0)->child(0)->get(Prop::padding).number(), 5);
    EXPECT_EQ(list->child(0)->child(0)->box().height, 10);
    EXPECT_EQ(list->box().x, 0);
}

TEST_F(WithDefaults, ReachTheLayoutAtOnce) {
    Node *row = window.add(Type::row);
    Node *first = window.add(Type::box, row);
    Node *second = window.add(Type::box, row);
    first->set(Prop::width, px(10));
    second->set(Prop::width, px(10));
    window.frame();
    EXPECT_EQ(second->box().x, 10);
    defaults.set(Type::row, Prop::gap, px(7));
    defaults.set(Surface::bar, Prop::padding, px(4));
    use();
    window.frame();
    EXPECT_EQ(first->box().x, 4);
    EXPECT_EQ(second->box().x, 21);
    window.check_picture();
    row->set(Prop::gap, px(0));
    window.frame();
    EXPECT_EQ(second->box().x, 14);
}

TEST_F(WithDefaults, TheNearestOneCountsForSidesToo) {
    Node *row = window.add(Type::row);
    Node *first = window.add(Type::box, row);
    Node *second = window.add(Type::box, row);
    for (Node *box : {first, second}) {
        box->set(Prop::width, px(10));
        box->set(Prop::height, px(10));
    }
    row->set(Prop::align, Value::choice(Align::start));
    const auto places = [&] {
        window.frame();
        window.check_picture();
        return std::pair(first->box().x, second->box().x);
    };
    using Places = std::pair<float, float>;
    defaults.set(Group::all(), Prop::padding, px(1));
    defaults.set(Type::row, Prop::padding_left, px(20));
    defaults.set(Type::row, Prop::column_gap, px(30));
    defaults.set(Type::box, Prop::margin_left, px(5));
    use();
    EXPECT_EQ(places(), Places(25, 70));
    // What an element says for all sides beats a default for one of them.
    row->set(Prop::padding, px(0));
    EXPECT_EQ(places(), Places(5, 50));
    row->set(Prop::gap, px(2));
    EXPECT_EQ(places(), Places(5, 22));
    first->set(Prop::margin, px(0));
    EXPECT_EQ(places(), Places(0, 17));
    // In the same place, the one for a side counts.
    row->set(Prop::padding_left, px(3));
    row->set(Prop::column_gap, px(4));
    first->set(Prop::margin_left, px(1));
    EXPECT_EQ(places(), Places(4, 23));
    // The default for a kind is nearer than the one for everything.
    row->unset(Prop::padding);
    row->unset(Prop::padding_left);
    defaults.set(Type::row, Prop::padding_left, {});
    defaults.set(Type::row, Prop::padding, px(6));
    defaults.set(Group::all(), Prop::padding_left, px(40));
    defaults.set(Type::box, Prop::padding_left, px(0));
    use();
    EXPECT_EQ(places().first, 7);
    // States in the defaults work as if the element had them.
    defaults.set(Type::row, Prop::padding_left, px(9), State::disabled);
    use();
    row->set(Prop::padding, px(0));
    EXPECT_EQ(places().first, 1);
    row->set(Prop::enabled, Value::boolean(false));
    EXPECT_EQ(places().first, 10);
}

TEST_F(WithDefaults, AValueThatChangesSlowlyIsNoNearer) {
    Node *row = window.add(Type::row);
    Node *box = window.add(Type::box, row);
    box->set(Prop::width, px(10));
    box->set(Prop::height, px(10));
    row->set(Prop::transition, px(0.1F));
    row->set(Prop::padding, px(11), State::disabled);
    defaults.set(Type::row, Prop::padding_left, px(20));
    defaults.set(Group::all(), Prop::padding, px(1));
    use();
    window.frame();
    EXPECT_EQ(box->box().x, 20);
    row->set(Prop::enabled, Value::boolean(false));
    window.settle();
    EXPECT_EQ(box->box().x, 11);
    row->set(Prop::enabled, Value::boolean(true));
    for (int i = 0; i < 4; ++i) {
        window.frame(20ms);
        EXPECT_EQ(box->box().x, 20);
    }
}

TEST_F(WithDefaults, AppearAndDisappear) {
    defaults.set(Type::box, Prop::opacity, px(0), State::enter);
    defaults.set(Type::box, Prop::opacity, px(0), State::leave);
    defaults.set(Group::all(), Prop::enter_transition, px(0.1F));
    defaults.set(Group::all(), Prop::leave_transition, px(0.4F));
    use();
    window.frame();
    Node *box = window.add(Type::box);
    box->set(Prop::height, px(20));
    box->set(Prop::background, Value::color(red));
    const auto alpha = [&](Clock::duration later) {
        window.frame(later);
        return static_cast<int>(window.canvas.at(5, 5).alpha);
    };
    window.frame();
    EXPECT_EQ(alpha(0ms), 0); // time starts with this frame
    EXPECT_GT(alpha(50ms), 0);
    EXPECT_LT(alpha(0ms), 255);
    EXPECT_EQ(alpha(60ms), 255);
    box->remove();
    EXPECT_EQ(alpha(0ms), 255);
    EXPECT_GT(alpha(300ms), 0);
    EXPECT_EQ(alpha(110ms), 0);
}

TEST_F(WithDefaults, RefuseWhatMakesNoSense) {
    EXPECT_FALSE(defaults.set(Type::text, Prop::gap, px(1)));             // texts have none
    EXPECT_FALSE(defaults.set(Type::text, Prop::color, px(1)));           // not a color
    EXPECT_FALSE(defaults.set(Type::text, Prop::text, Value::text("x"))); // for one element
    EXPECT_FALSE(defaults.set(Type::text, Prop::size, px(std::nanf(""))));
    EXPECT_FALSE(defaults.set(Type::text, Prop::tooltip_delay, px(1), State::hover));
    EXPECT_FALSE(defaults.set(Type::button, Prop::on_click, Value::callback(1)));
    EXPECT_TRUE(defaults.set(Type::text, Prop::size, px(1e9F))); // the nearest one that does
    EXPECT_EQ(defaults.find(Type::text, Prop::size, 1)->number(), 1000);
    EXPECT_EQ(defaults.find(Type::text, Prop::color, 1), nullptr);
}

// --- What used to be the same for everybody ---

TEST_F(WithDefaults, TheRingAroundTheFocus) {
    Node *button = window.add(Type::button);
    for (const Prop margin : {Prop::margin_left, Prop::margin_top}) {
        button->set(margin, px(20));
    }
    button->set(Prop::width, px(40));
    button->set(Prop::height, px(20));
    button->set(Prop::align_self, Value::choice(Align::start));
    window.frame();
    button->focus();
    window.frame();
    window.check_picture();
    // Outside of the element, which has to be drawn and removed as well.
    button->set(Prop::focus_width, px(3));
    button->set(Prop::focus_offset, px(4));
    button->set(Prop::focus_color, Value::color(red));
    window.frame();
    window.check_picture();
    EXPECT_EQ(window.canvas.at(14, 30), red);
    button->set(Prop::focus_offset, px(-3));
    window.frame();
    window.check_picture();
    EXPECT_NE(window.canvas.at(14, 30), red);
    EXPECT_EQ(window.canvas.at(21, 30), red);
    button->set(Prop::focus_offset, px(4));
    window.frame();
    window.tree.clear_focus();
    window.frame();
    window.check_picture();
    EXPECT_NE(window.canvas.at(14, 30), red);
    // An element that says how it looks with the focus needs no ring, unless it
    // asks for one.
    button->unset(Prop::focus_width);
    button->set(Prop::background, Value::color(blue), State::focused);
    button->focus();
    window.frame();
    EXPECT_NE(window.canvas.at(14, 30), red);
    button->set(Prop::focus_width, px(3));
    window.frame();
    EXPECT_EQ(window.canvas.at(14, 30), red);
}

TEST_F(WithDefaults, TimesAndDistancesOfThePointer) {
    Node *button = window.add(Type::button);
    button->set(Prop::width, px(100));
    button->set(Prop::height, px(50));
    button->set(Prop::on_double_click, window.note());
    button->set(Prop::on_long_press, window.note());
    button->set(Prop::on_drag, window.note());
    button->set(Prop::tooltip, Value::text("help"));
    button->set(Prop::double_click_time, px(0.1F));
    button->set(Prop::long_press_time, px(2));
    button->set(Prop::drag_distance, px(20));
    button->set(Prop::tooltip_delay, px(3));
    window.frame();
    window.move(10, 10);
    EXPECT_EQ(window.timer, window.now + 3s);
    window.button(true);
    EXPECT_EQ(window.timer, window.now + 2s);
    window.move(25, 10);
    EXPECT_TRUE(window.log.empty()); // not far enough yet
    window.move(31, 10);
    EXPECT_FALSE(window.log.empty());
    window.button(false);
    window.log.clear();
    window.click(10, 10);
    window.now += 90ms;
    window.click(10, 10);
    EXPECT_EQ(window.log.size(), 1U);
    window.now += 10s;
    window.click(10, 10);
    window.now += 110ms;
    window.click(10, 10);
    EXPECT_EQ(window.log.size(), 1U);
}

TEST_F(WithDefaults, ScrollbarsAndSteps) {
    Node *area = window.add(Type::scroll);
    area->set(Prop::height, px(100));
    Node *inside = window.add(Type::box, area);
    inside->set(Prop::height, px(1000));
    area->set(Prop::scrollbar_color, Value::color(red));
    window.frame();
    EXPECT_EQ(window.canvas.at(195, 10), red);
    EXPECT_NE(window.canvas.at(180, 10), red);
    area->set(Prop::scrollbar_width, px(20));
    area->set(Prop::scrollbar_margin, px(0));
    area->set(Prop::scrollbar_radius, px(0));
    window.frame();
    window.check_picture();
    EXPECT_EQ(window.canvas.at(199, 0), red);
    EXPECT_EQ(window.canvas.at(180, 23), red);
    EXPECT_NE(window.canvas.at(180, 24), red);
    area->set(Prop::scrollbar_min_length, px(50));
    window.frame();
    EXPECT_EQ(window.canvas.at(180, 49), red);

    area->set(Prop::scroll_speed, px(2));
    area->set(Prop::scroll_transition, px(0));
    window.move(10, 10);
    window.tree.pointer_scroll({.delta = {0, 15}, .notches = {0, 1}}, {}, window.now);
    EXPECT_EQ(area->scroll_position(), 30);
    area->set(Prop::page_step, px(70));
    inside->set(Prop::focusable, Value::boolean(true));
    inside->focus();
    window.key(Key::page_down);
    EXPECT_EQ(area->scroll_position(), 100);
    area->set(Prop::page_step, Value::percent(50));
    window.key(Key::page_down);
    EXPECT_EQ(area->scroll_position(), 150);
}

TEST_F(WithDefaults, HowFarAroundAScrollbarItCanBeTaken) {
    Node *area = window.add(Type::scroll);
    area->set(Prop::height, px(100));
    window.add(Type::box, area)->set(Prop::height, px(1000));
    area->set(Prop::scrollbar_width, px(4));
    area->set(Prop::scrollbar_margin, px(2));
    const auto drag = [&](float x) {
        window.frame();
        window.move(x, 10);
        window.button(true);
        window.move(x, 40);
        window.button(false);
        const bool moved = area->scroll_position() > 0;
        area->scroll_to(0);
        return moved;
    };
    // The bar begins at 194.
    EXPECT_TRUE(drag(191));
    EXPECT_FALSE(drag(185));
    area->set(Prop::scrollbar_grab, px(0));
    EXPECT_FALSE(drag(191));
    area->set(Prop::scrollbar_grab, px(20));
    EXPECT_TRUE(drag(185));
}

TEST_F(WithDefaults, WhatCountsAsAFlick) {
    Node *area = window.add(Type::scroll);
    area->set(Prop::height, px(100));
    window.add(Type::box, area)->set(Prop::height, px(5000));
    // How far it glides after a finger moved by some pixels every 10 ms, the
    // last time by `last`, and rested.
    const auto glide = [&](float step, float last, std::chrono::milliseconds rest) {
        window.frame();
        float y = 95;
        window.tree.touch_down(1, {10, y}, window.now);
        for (int i = 0; i < 8; ++i) {
            window.now += 10ms;
            y -= i == 7 ? last : step;
            window.tree.touch_move(1, {10, y}, window.now);
        }
        window.now += rest;
        const double before = area->scroll_position();
        window.tree.touch_up(1, window.now);
        window.settle();
        return area->scroll_position() - before;
    };
    EXPECT_GT(glide(8, 8, 50ms), 50);
    EXPECT_EQ(glide(8, 8, 90ms), 0);
    area->set(Prop::flick_pause, px(0.2F));
    EXPECT_GT(glide(8, 8, 90ms), 50);
    area->set(Prop::flick_min_speed, px(1000));
    EXPECT_EQ(glide(8, 8, 0ms), 0);
    area->set(Prop::flick_min_speed, px(50));
    const double calm = glide(8, 2, 0ms);
    area->set(Prop::flick_smoothing, px(0));
    const double last = glide(8, 2, 0ms);
    EXPECT_NEAR(last, 200 * 0.25, 2);
    EXPECT_GT(calm, last * 1.5);
}

TEST_F(WithDefaults, StepsOfASliderWithoutASize) {
    Node *slider = window.add(Type::slider);
    slider->set(Prop::max, px(50));
    slider->set(Prop::step, px(0));
    slider->focus();
    window.frame();
    window.key(Key::right);
    EXPECT_FLOAT_EQ(slider->target(Prop::value).number(), 0.5F);
    slider->set(Prop::key_step, px(3));
    window.key(Key::right);
    EXPECT_FLOAT_EQ(slider->target(Prop::value).number(), 3.5F);
    slider->set(Prop::key_step, Value::percent(20));
    window.key(Key::right);
    EXPECT_FLOAT_EQ(slider->target(Prop::value).number(), 13.5F);
}

TEST_F(WithDefaults, TabsAreAsWideAsTheConfigLikes) {
    window.add(Type::text)->set(Prop::text, Value::text("a\tb"));
    window.frame();
    EXPECT_EQ(window.text.tab_width, 8);
    window.tree.root().set(Prop::tab_width, px(4));
    window.frame();
    EXPECT_EQ(window.text.tab_width, 4);
}

TEST_F(WithDefaults, SeparatorsStretchUnlessTheConfigSaysNo) {
    Node *row = window.add(Type::row);
    row->set(Prop::height, px(30));
    Node *line = window.add(Type::separator, row);
    window.frame();
    EXPECT_EQ(line->box().height, 30);
    ASSERT_TRUE(line->get(Prop::align_self)) << "it is in defaults.toml, not in the code";
    EXPECT_EQ(line->get(Prop::align_self).choice<Align>(), Align::stretch);
    defaults.set(Type::separator, Prop::align_self, Value::choice(Align::center));
    defaults.set(Type::separator, Prop::height, px(10));
    use();
    window.frame();
    EXPECT_EQ(line->box().y, 10);
}

TEST_F(WithDefaults, SizesOfControls) {
    window.tree.root().set(Prop::align, Value::choice(Align::start));
    for (const Type type :
         {Type::slider, Type::progress, Type::switch_, Type::ring, Type::graph, Type::entry}) {
        SCOPED_TRACE(name(type));
        Node *node = window.add(type);
        window.frame();
        EXPECT_EQ(node->box().width, initial_value(type, Prop::natural_width).number());
        node->set(Prop::natural_width, px(77));
        window.frame();
        EXPECT_EQ(node->box().width, 77);
        node->remove();
    }
}

TEST_F(WithDefaults, PasswordsShowWhatTheConfigLikes) {
    Node *entry = window.add(Type::entry);
    entry->set(Prop::password, Value::boolean(true));
    entry->focus();
    window.frame();
    window.type("abc");
    window.frame();
    EXPECT_TRUE(shaped("\u2022\u2022\u2022"));
    entry->set(Prop::password_character, Value::text("*-"));
    window.frame();
    EXPECT_TRUE(shaped("*-*-*-"));
    window.key(Key::left);
    window.key(Key::backspace);
    EXPECT_EQ(std::string(entry->secret().begin(), entry->secret().end()), "ac");
    // Nothing at all, so nobody sees how long it is.
    entry->set(Prop::password_character, Value::text(""));
    entry->set(Prop::placeholder, Value::text("Password"));
    window.frame();
    EXPECT_FALSE(shaped("Password"));
    window.key(Key::right);
    window.type("d");
    EXPECT_EQ(std::string(entry->secret().begin(), entry->secret().end()), "acd");
    window.check_picture();
}

} // namespace
} // namespace minnow::ui
