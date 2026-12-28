#include "support.hpp"

#include <gtest/gtest.h>

#include <array>
#include <limits>

namespace minnow::ui {
namespace {

using namespace test;

Node *box_at(Window &window, float x, float y, float width, float height, std::string_view id,
             Node *parent = nullptr, Type type = Type::box) {
    Node *node = window.add(type, parent);
    node->set(Prop::position, Value::choice(Position::absolute));
    node->set(Prop::left, px(x));
    node->set(Prop::top, px(y));
    node->set(Prop::width, px(width));
    node->set(Prop::height, px(height));
    node->set(Prop::id, Value::text(id));
    return node;
}

TEST(Input, FindsTheTopmostElement) {
    Window window;
    Node *below = box_at(window, 0, 0, 50, 50, "below");
    below->set(Prop::on_click, window.note());
    Node *above = box_at(window, 20, 20, 50, 50, "above");
    above->set(Prop::on_click, window.note());
    Node *quiet = box_at(window, 0, 0, 200, 100, "quiet");
    window.frame();
    // An element that is not drawn and wants nothing is not in the way.
    EXPECT_EQ(window.tree.hit({10, 10}), below);
    EXPECT_EQ(window.tree.hit({30, 30}), above);
    EXPECT_EQ(window.tree.hit({69.9F, 69.9F}), above);
    EXPECT_EQ(window.tree.hit({70, 70}), nullptr);
    EXPECT_EQ(window.tree.hit({-1, 10}), nullptr);
    EXPECT_EQ(window.tree.hit({std::numeric_limits<float>::quiet_NaN(), 10}), nullptr);
    // One with a background hides what is behind it.
    quiet->set(Prop::background, Value::color({0, 0, 0, 255}));
    EXPECT_EQ(window.tree.hit({10, 10}), quiet);
}

TEST(Input, RoundCornersAndClipsCount) {
    Window window;
    Node *round = box_at(window, 0, 0, 40, 40, "round");
    round->set(Prop::radius, px(20));
    round->set(Prop::overflow, Value::choice(Overflow::hidden));
    round->set(Prop::on_click, window.note());
    Node *inside = box_at(window, 30, 10, 40, 40, "inside", round);
    inside->set(Prop::on_click, window.note());
    window.frame();
    EXPECT_EQ(window.tree.hit({20, 20}), round);
    EXPECT_EQ(window.tree.hit({2, 2}), nullptr);
    EXPECT_EQ(window.tree.hit({35, 20}), inside);
    EXPECT_EQ(window.tree.hit({38, 38}), nullptr);
    EXPECT_EQ(window.tree.hit({50, 20}), nullptr);
    round->set(Prop::overflow, Value::choice(Overflow::visible));
    window.frame();
    EXPECT_EQ(window.tree.hit({50, 20}), inside);
}

TEST(Input, EnterAndLeaveFollowTheParents) {
    Window window;
    Node *outer = box_at(window, 0, 0, 60, 60, "outer");
    Node *a = box_at(window, 0, 0, 20, 60, "a", outer);
    Node *b = box_at(window, 20, 0, 20, 60, "b", outer);
    for (Node *node : {outer, a, b}) {
        node->set(Prop::on_enter, window.note());
        node->set(Prop::on_leave, window.note());
    }
    window.frame();
    window.move(10, 10);
    EXPECT_EQ(window.take_log(), "on_enter outer, on_enter a");
    EXPECT_TRUE(outer->has_state(State::hover));
    window.move(12, 10);
    EXPECT_EQ(window.take_log(), "");
    window.move(30, 10);
    EXPECT_EQ(window.take_log(), "on_leave a, on_enter b");
    EXPECT_FALSE(a->has_state(State::hover));
    EXPECT_TRUE(outer->has_state(State::hover));
    window.move(50, 10);
    EXPECT_EQ(window.take_log(), "on_leave b");
    window.tree.pointer_leave();
    EXPECT_EQ(window.take_log(), "on_leave outer");
    EXPECT_FALSE(outer->has_state(State::hover));
}

TEST(Input, HoverFollowsWhatMovesUnderThePointer) {
    Window window;
    Node *a = box_at(window, 0, 0, 20, 20, "a");
    a->set(Prop::on_enter, window.note());
    a->set(Prop::on_leave, window.note());
    window.frame();
    window.move(10, 10);
    window.take_log();
    a->set(Prop::left, px(100));
    window.settle();
    EXPECT_EQ(window.take_log(), "on_leave a");
    a->set(Prop::left, px(0));
    window.settle();
    EXPECT_EQ(window.take_log(), "on_enter a");
    a->set(Prop::visible, Value::boolean(false));
    window.settle();
    EXPECT_FALSE(a->has_state(State::hover));
}

// Hovering moves it away, so it is no longer hovered and comes back.
TEST(Input, HoverThatChasesItselfComesToRest) {
    for (const float transition : {0.F, 0.05F}) {
        Window window;
        Node *node = box_at(window, 0, 0, 20, 20, "a");
        node->set(Prop::transition, px(transition));
        node->set(Prop::left, px(50), State::hover);
        window.frame();
        window.move(5, 5);
        window.settle();
        window.check_picture();
        // The next movement counts again.
        window.move(100, 50);
        window.settle();
        EXPECT_FALSE(node->has_state(State::hover));
        EXPECT_EQ(node->box().x, 0);
    }
}

TEST(Input, ClicksOfEveryKind) {
    Window window;
    Node *node = box_at(window, 0, 0, 40, 40, "a");
    for (const Prop prop : {Prop::on_press, Prop::on_release, Prop::on_click, Prop::on_double_click,
                            Prop::on_right_click, Prop::on_middle_click}) {
        node->set(prop, window.note());
    }
    window.frame();
    window.move(10, 10);
    window.button(true);
    EXPECT_TRUE(node->has_state(State::pressed));
    window.button(false);
    EXPECT_FALSE(node->has_state(State::pressed));
    EXPECT_EQ(window.take_log(), "on_press a, on_release a, on_click a");
    // Two slow clicks are not a double click.
    window.now += 500ms;
    window.click(10, 10);
    EXPECT_EQ(window.take_log(), "on_press a, on_release a, on_click a");
    window.now += 100ms;
    window.click(11, 10);
    EXPECT_EQ(window.take_log(), "on_press a, on_release a, on_click a, on_double_click a");
    window.now += 500ms;
    window.click(10, 10);
    EXPECT_EQ(window.take_log(), "on_press a, on_release a, on_click a");
    window.click(10, 10, Button::right);
    EXPECT_EQ(window.take_log(), "on_press a, on_release a, on_right_click a");
    window.click(10, 10, Button::middle);
    EXPECT_EQ(window.take_log(), "on_press a, on_release a, on_middle_click a");
    window.click(10, 10, Button::back);
    EXPECT_EQ(window.take_log(), "on_press a, on_release a");
}

TEST(Input, LettingGoElsewhereIsNoClick) {
    Window window;
    Node *a = box_at(window, 0, 0, 20, 20, "a");
    a->set(Prop::on_click, window.note());
    Node *b = box_at(window, 30, 0, 20, 20, "b");
    b->set(Prop::on_click, window.note());
    b->set(Prop::on_enter, window.note());
    window.frame();
    window.move(10, 10);
    window.button(true);
    window.move(40, 10);
    // Everything else stays quiet while the button is held.
    EXPECT_EQ(window.take_log(), "");
    window.button(false);
    EXPECT_EQ(window.take_log(), "on_enter b");
}

TEST(Input, ClicksReachTheElementAroundThatWantsThem) {
    Window window;
    Node *button = window.add(Type::button);
    button->set(Prop::id, Value::text("button"));
    button->set(Prop::on_click, window.note());
    Node *label = window.add(Type::text, button);
    label->set(Prop::text, Value::text("label"));
    window.frame();
    window.click(label->box().x + 1, label->box().y + 1);
    EXPECT_EQ(window.take_log(), "on_click button");
}

TEST(Input, HandlersMayDestroyAnything) {
    for (const Prop prop :
         {Prop::on_enter, Prop::on_press, Prop::on_release, Prop::on_click, Prop::on_double_click,
          Prop::on_leave, Prop::on_drag, Prop::on_focus, Prop::on_change, Prop::on_key,
          Prop::on_blur, Prop::on_scroll, Prop::on_submit, Prop::on_long_press}) {
        for (const Type type : {Type::box, Type::entry, Type::slider, Type::switch_}) {
            for (const bool everything : {false, true}) {
                Window window;
                Node *outer = box_at(window, 0, 0, 100, 100, "outer");
                Node *node = box_at(window, 0, 0, 60, 40, "node", outer, type);
                const auto destroy = window.on([&, everything](Node &self, const Event &) {
                    if (everything) {
                        window.tree.root().remove_children();
                    } else {
                        self.remove();
                    }
                    return false;
                });
                if (!node->set(prop, destroy)) {
                    continue;
                }
                node->set(Prop::focusable, Value::boolean(true));
                const Handle handle = node->handle();
                window.frame();
                window.click(10, 10);
                window.click(10, 10);
                window.type("a");
                window.key(Key::left);
                window.key(Key::enter);
                window.tree.pointer_scroll({.delta = {0, 5}, .notches = {}}, {}, window.now);
                window.move(12, 12);
                window.button(true);
                window.now += 1s;
                window.wake();
                window.move(50, 30);
                window.button(false);
                window.key(Key::tab);
                window.tree.pointer_leave();
                window.settle();
                window.check_picture();
                if (window.context.find(handle) == nullptr) {
                    EXPECT_LE(window.context.node_count(), 2U);
                }
            }
        }
    }
}

TEST(Input, LongPressNeedsATimerAndNoClickFollows) {
    Window window;
    Node *node = box_at(window, 0, 0, 40, 40, "a");
    node->set(Prop::on_click, window.note());
    node->set(Prop::on_long_press, window.note());
    window.frame();
    window.move(10, 10);
    EXPECT_FALSE(window.timer);
    window.button(true);
    ASSERT_TRUE(window.timer);
    EXPECT_EQ(*window.timer, window.now + 500ms);
    window.now += 200ms;
    window.wake(); // too early
    EXPECT_EQ(window.take_log(), "");
    ASSERT_TRUE(window.timer);
    window.now += 300ms;
    window.wake();
    EXPECT_EQ(window.take_log(), "on_long_press a");
    window.button(false);
    EXPECT_EQ(window.take_log(), "");

    // Short, or with a movement, it is none.
    window.button(true);
    window.button(false);
    EXPECT_EQ(window.take_log(), "on_click a");
    EXPECT_FALSE(window.timer);
    window.button(true);
    window.move(30, 10);
    EXPECT_FALSE(window.timer);
    window.button(false);
}

TEST(Input, DragReportsTheWayFromTheStart) {
    Window window;
    Node *node = box_at(window, 10, 10, 40, 40, "a");
    std::vector<std::pair<Event::Phase, float>> seen;
    node->set(Prop::on_drag, window.on([&](Node &, const Event &event) {
        seen.emplace_back(event.phase, event.delta.x);
        return true;
    }));
    node->set(Prop::on_click, window.note());
    window.frame();
    window.move(20, 20);
    window.button(true);
    window.move(22, 20);
    EXPECT_TRUE(seen.empty());
    window.move(30, 20);
    window.move(150, 20);
    window.button(false);
    using enum Event::Phase;
    const std::vector<std::pair<Event::Phase, float>> expected{
        {start, 0}, {move, 10}, {move, 130}, {end, 130}};
    EXPECT_EQ(seen, expected);
    EXPECT_EQ(window.take_log(), "");
}

TEST(Input, DisabledElementsDoNothing) {
    Window window;
    Node *outer = box_at(window, 0, 0, 60, 60, "outer");
    Node *node = box_at(window, 0, 0, 40, 40, "a", outer, Type::button);
    node->set(Prop::on_click, window.note());
    node->set(Prop::on_enter, window.note());
    node->set(Prop::background, Value::color({1, 1, 1, 255}));
    node->set(Prop::background, Value::color({9, 9, 9, 255}), State::disabled);
    outer->set(Prop::enabled, Value::boolean(false));
    window.frame();
    EXPECT_FALSE(node->enabled());
    EXPECT_EQ(node->get(Prop::background).color(), (paint::Color{9, 9, 9, 255}));
    window.click(10, 10);
    EXPECT_FALSE(window.tree.focus_next());
    EXPECT_EQ(window.take_log(), "");
    EXPECT_FALSE(node->has_state(State::hover));
    outer->set(Prop::enabled, Value::boolean(true));
    EXPECT_EQ(node->get(Prop::background).color(), (paint::Color{1, 1, 1, 255}));
    window.click(11, 10);
    EXPECT_NE(window.take_log().find("on_click a"), std::string::npos);
}

TEST(Input, CursorAndTooltip) {
    Window window;
    Node *button = box_at(window, 0, 0, 40, 40, "a", nullptr, Type::button);
    button->set(Prop::on_click, window.note());
    button->set(Prop::tooltip, Value::text("What it does"));
    Node *entry = box_at(window, 50, 0, 40, 40, "b", nullptr, Type::entry);
    entry->set(Prop::enabled, Value::boolean(true));
    window.frame();
    window.move(10, 10);
    EXPECT_EQ(window.cursor, Cursor::pointer);
    ASSERT_TRUE(window.timer);
    EXPECT_FALSE(window.tooltip);
    window.now = *window.timer;
    window.wake();
    EXPECT_EQ(window.tooltip, "What it does");
    EXPECT_FALSE(window.timer);
    window.move(60, 10);
    EXPECT_EQ(window.cursor, Cursor::text);
    EXPECT_FALSE(window.tooltip);
    entry->set(Prop::cursor, Value::choice(Cursor::wait));
    window.settle();
    window.move(61, 10);
    EXPECT_EQ(window.cursor, Cursor::wait);
    window.move(150, 90);
    EXPECT_EQ(window.cursor, Cursor::default_);
    // A click before the time is up means that nobody needs it.
    window.click(10, 10);
    EXPECT_FALSE(window.timer);
    // It never outlives its element.
    window.move(150, 90);
    window.move(10, 10);
    button->remove();
    window.settle();
    window.now += 10s;
    window.wake();
    EXPECT_FALSE(window.tooltip);
    EXPECT_FALSE(window.timer);
}

TEST(Input, TooltipsFollowTheirElement) {
    Window window;
    Node *outer = box_at(window, 0, 0, 60, 60, "outer");
    Node *node = box_at(window, 0, 0, 40, 40, "a", outer);
    node->set(Prop::tooltip, Value::text("80 %"));
    window.frame();
    const auto show = [&] {
        window.move(10, 10);
        window.now += 1s;
        window.wake();
    };
    show();
    EXPECT_EQ(window.tooltip, "80 %");
    node->set(Prop::tooltip, Value::text("79 %"));
    window.settle();
    EXPECT_EQ(window.tooltip, "79 %");
    node->set(Prop::tooltip, Value::text(""));
    window.settle();
    EXPECT_FALSE(window.tooltip);
    node->set(Prop::tooltip, Value::text("back"));
    window.settle();
    show();
    EXPECT_EQ(window.tooltip, "back");
    node->remove();
    window.settle();
    EXPECT_FALSE(window.tooltip);
    outer->set(Prop::tooltip, Value::text("outer"));
    window.settle();
    show();
    EXPECT_EQ(window.tooltip, "outer");
    window.hide();
    EXPECT_FALSE(window.tooltip);
}

TEST(Input, SliderFollowsPointerAndKeys) {
    Window window;
    Node *slider = box_at(window, 0, 0, 110, 20, "a", nullptr, Type::slider);
    slider->set(Prop::knob_size, px(10));
    slider->set(Prop::step, px(5));
    slider->set(Prop::focusable, Value::boolean(true));
    std::vector<std::pair<float, bool>> seen;
    slider->set(Prop::on_change, window.on([&](Node &, const Event &event) {
        seen.emplace_back(event.value, event.dragging);
        return true;
    }));
    window.frame();
    window.move(55, 10);
    window.button(true);
    window.move(56, 10); // less than a step
    window.move(500, 10);
    window.button(false);
    EXPECT_EQ(seen, (std::vector<std::pair<float, bool>>{{50, true}, {100, true}, {100, false}}));
    seen.clear();
    window.key(Key::left);
    window.key(Key::page_down);
    window.key(Key::home);
    window.key(Key::down); // already at the end
    EXPECT_EQ(seen, (std::vector<std::pair<float, bool>>{{95, false}, {85, false}, {0, false}}));
    slider->set(Prop::min, px(100));
    slider->set(Prop::max, px(-100));
    window.settle();
    window.click(20, 10);
    window.settle();
    window.check_picture();
}

TEST(Input, SwitchTurnsOnAndOff) {
    Window window;
    Node *node = window.add(Type::switch_);
    std::vector<bool> seen;
    node->set(Prop::on_change, window.on([&](Node &, const Event &event) {
        seen.push_back(event.checked);
        return true;
    }));
    window.frame();
    const paint::Rect box = node->box();
    window.click(box.x + 3, box.y + 3);
    EXPECT_TRUE(node->get(Prop::checked).boolean());
    window.key(Key::tab);
    window.key(Key::space);
    EXPECT_EQ(seen, (std::vector<bool>{true, false}));
}

TEST(Input, TabGoesThroughEverythingAndAround) {
    Window window;
    std::vector<Node *> nodes;
    for (const Type type : {Type::button, Type::box, Type::entry, Type::slider}) {
        nodes.push_back(window.add(type));
    }
    nodes[0]->set(Prop::on_click, window.note());
    Node *hidden = window.add(Type::entry);
    hidden->set(Prop::visible, Value::boolean(false));
    window.add(Type::entry)->set(Prop::enabled, Value::boolean(false));
    window.add(Type::entry)->set(Prop::focusable, Value::boolean(false));
    window.frame();
    EXPECT_TRUE(window.key(Key::tab));
    EXPECT_EQ(window.tree.focused(), nodes[0]);
    EXPECT_TRUE(nodes[0]->has_state(State::focused));
    window.key(Key::tab);
    EXPECT_EQ(window.tree.focused(), nodes[2]);
    window.key(Key::tab);
    EXPECT_EQ(window.tree.focused(), nodes[3]);
    window.key(Key::tab);
    EXPECT_EQ(window.tree.focused(), nodes[0]);
    window.key(Key::left_tab, {.shift = true});
    EXPECT_EQ(window.tree.focused(), nodes[3]);
    nodes[3]->remove();
    EXPECT_EQ(window.tree.focused(), nullptr);
    window.key(Key::tab, {.shift = true});
    EXPECT_EQ(window.tree.focused(), nodes[2]);
}

TEST(Input, EnterAndSpaceActivate) {
    Window window;
    Node *button = window.add(Type::button);
    button->set(Prop::id, Value::text("b"));
    button->set(Prop::on_click, window.note());
    window.frame();
    EXPECT_FALSE(window.key(Key::enter));
    button->focus();
    EXPECT_TRUE(window.key(Key::enter));
    EXPECT_TRUE(window.key(Key::space));
    EXPECT_TRUE(window.key(Key::keypad_enter));
    EXPECT_TRUE(window.key(Key::enter, {}, true)); // held down
    EXPECT_EQ(window.take_log(), "on_click b, on_click b, on_click b");
}

TEST(Input, KeysGoOutwardsUntilSomeoneTakesThem) {
    Window window;
    Node *outer = window.add(Type::column);
    outer->set(Prop::id, Value::text("outer"));
    outer->set(Prop::on_key, window.note()); // takes them
    window.tree.root().set(Prop::id, Value::text("root"));
    window.tree.root().set(Prop::on_key, window.note());
    Node *button = window.add(Type::button, outer);
    button->set(Prop::id, Value::text("button"));
    button->set(Prop::on_click, window.note());
    button->set(Prop::on_key, window.on([&](Node &, const Event &event) {
        window.log.push_back("button saw " + std::to_string(static_cast<unsigned>(event.key)));
        return false;
    }));
    window.frame();
    button->focus();
    EXPECT_TRUE(window.key(Key::escape));
    EXPECT_EQ(window.take_log(), "button saw 65307, on_key outer");
    // Without a focus only the root hears them.
    window.tree.clear_focus();
    EXPECT_TRUE(window.key(Key::escape));
    EXPECT_EQ(window.take_log(), "on_key root");
}

TEST(Input, ClickingAButtonLeavesTheFocusInTheEntry) {
    Window window;
    Node *entry = box_at(window, 0, 0, 40, 20, "entry", nullptr, Type::entry);
    Node *button = box_at(window, 50, 0, 40, 20, "button", nullptr, Type::button);
    button->set(Prop::on_click, window.note());
    window.frame();
    window.click(10, 10);
    EXPECT_EQ(window.tree.focused(), entry);
    window.click(60, 10);
    EXPECT_EQ(window.tree.focused(), entry);
    button->set(Prop::focusable, Value::boolean(true));
    window.click(60, 10);
    EXPECT_EQ(window.tree.focused(), button);
    // Only keyboard users need to see where it is.
    EXPECT_FALSE(button->has_state(State::focused));
    window.key(Key::tab);
    window.key(Key::tab);
    EXPECT_TRUE(button->has_state(State::focused));
}

TEST(Input, HandlersCannotMoveTheFocusForever) {
    Window window;
    Node *a = window.add(Type::entry);
    Node *b = window.add(Type::entry);
    int focused = 0;
    int refused = 0;
    const auto take = [&](Node *other) {
        return window.on([&, other](Node &, const Event &) {
            ++focused;
            refused += other->focus() ? 0 : 1;
            return true;
        });
    };
    a->set(Prop::on_focus, take(b));
    b->set(Prop::on_focus, take(a));
    window.frame();
    // Each time that the user does something, it starts again.
    for (int time = 1; time <= 3; ++time) {
        window.tree.clear_focus();
        EXPECT_TRUE(a->focus());
        EXPECT_EQ(refused, time);
        EXPECT_LT(focused, time * 20);
        EXPECT_NE(window.tree.focused(), nullptr);
    }
    // Also if both of them want to keep it.
    a->unset(Prop::on_focus);
    b->unset(Prop::on_focus);
    a->set(Prop::on_blur, take(a));
    b->set(Prop::on_blur, take(b));
    focused = 0;
    a->focus();
    b->focus();
    EXPECT_GT(focused, 0);
    EXPECT_LT(focused, 40);
}

TEST(Input, TheFocusComesOnce) {
    Window window;
    Node *a = window.add(Type::entry);
    Node *b = window.add(Type::entry);
    Node *c = window.add(Type::entry);
    a->set(Prop::on_blur, window.on([&](Node &, const Event &) { return c->focus(); }));
    b->set(Prop::on_focus, window.note());
    c->set(Prop::on_focus, window.note());
    window.frame();
    a->focus();
    b->focus();
    EXPECT_EQ(window.tree.focused(), c);
    EXPECT_EQ(window.take_log(), "on_focus ");
}

TEST(Input, AutofocusWorksWhenItAppears) {
    Window window;
    window.frame();
    Node *entry = window.add(Type::entry);
    entry->set(Prop::autofocus, Value::boolean(true));
    window.frame();
    EXPECT_EQ(window.tree.focused(), entry);
}

TEST(Input, AutofocusScrollsToWhatAppears) {
    Window window(100, 50);
    Node *area = window.add(Type::scroll);
    area->set(Prop::height, px(50));
    window.add(Type::box, area)->set(Prop::height, px(200));
    window.frame();
    Node *entry = window.add(Type::entry, area);
    entry->set(Prop::height, px(20));
    entry->set(Prop::autofocus, Value::boolean(true));
    window.frame();
    EXPECT_EQ(window.tree.focused(), entry);
    EXPECT_EQ(entry->box().y, 30);
}

TEST(Input, TouchClicksScrollsAndLeavesNoHover) {
    Window window(100, 50);
    Node *area = window.add(Type::scroll);
    area->set(Prop::height, px(50));
    std::vector<Node *> items;
    for (int i = 0; i < 20; ++i) {
        items.push_back(window.add(Type::button, area));
        items.back()->set(Prop::height, px(20));
        items.back()->set(Prop::on_click, window.note());
    }
    window.frame();
    window.tree.touch_down(7, {10, 10}, window.now);
    window.tree.touch_down(8, {10, 45}, window.now); // another finger changes nothing
    window.tree.touch_up(8, window.now);
    window.tree.touch_up(7, window.now);
    EXPECT_EQ(window.take_log(), "on_click ");
    EXPECT_FALSE(items[0]->has_state(State::hover));

    window.tree.touch_down(7, {10, 40}, window.now);
    for (int y = 38; y >= 10; y -= 2) {
        window.now += 10ms;
        window.tree.touch_move(7, {10, static_cast<float>(y)}, window.now);
    }
    const double moved = area->scroll_position();
    EXPECT_GT(moved, 15);
    window.tree.touch_up(7, window.now);
    EXPECT_EQ(window.take_log(), "");
    window.settle();
    // It glides on, and then rests.
    EXPECT_GT(area->scroll_position(), moved + 10);
    window.check_picture();
}

// The ways an element can go away while the user is doing something with it.
enum class Going : std::uint8_t { hidden, around_hidden, fading, around_fading, disabled, removed };
constexpr std::array ways{Going::hidden,        Going::around_hidden, Going::fading,
                          Going::around_fading, Going::disabled,      Going::removed};

void take_away(Node &node, Node &around, Going way) {
    const bool fades = way == Going::fading || way == Going::around_fading;
    Node &target = way == Going::around_hidden || way == Going::around_fading ? around : node;
    if (fades) {
        Transition slow;
        slow.duration = 0.2F;
        target.set(Prop::transition, Value::transitions({&slow, 1}));
        target.set(Prop::opacity, px(0), State::leave);
    }
    if (way == Going::disabled) {
        target.set(Prop::enabled, Value::boolean(false));
    } else if (way == Going::removed) {
        target.remove();
    } else {
        target.set(Prop::visible, Value::boolean(false));
    }
}

TEST(Input, GoingAwayEndsAPress) {
    for (const Going way : ways) {
        for (const Type type : {Type::box, Type::button, Type::slider, Type::switch_, Type::entry,
                                Type::scroll, Type::list}) {
            for (const bool touch : {false, true}) {
                for (const bool at_once : {false, true}) {
                    Window window;
                    Node *around = box_at(window, 0, 0, 100, 60, "around");
                    Node *node = box_at(window, 0, 0, 80, 40, "node", around, type);
                    node->set(Prop::text, Value::text("some words"));
                    node->set(Prop::count, px(100));
                    if (type == Type::scroll) {
                        window.add(Type::box, node)->set(Prop::height, px(500));
                    }
                    for (const Prop prop :
                         {Prop::on_click, Prop::on_release, Prop::on_change, Prop::on_long_press}) {
                        node->set(prop, window.note());
                    }
                    const Handle handle = node->handle();
                    window.settle();
                    const auto move = [&](float x, float y) {
                        window.now += 10ms;
                        touch ? window.tree.touch_move(1, {x, y}, window.now) : window.move(x, y);
                    };
                    if (touch) {
                        window.tree.touch_down(1, {78, 10}, window.now);
                    } else {
                        window.move(78, 10);
                        window.button(true);
                    }
                    move(70, 20);
                    window.take_log();
                    take_away(*node, *around, way);
                    if (!at_once) {
                        window.frame(16ms);
                        window.check_picture();
                    }
                    move(20, 30);
                    move(60, 8);
                    window.now += 1s;
                    window.wake();
                    touch ? window.tree.touch_up(1, window.now) : window.button(false);
                    window.settle();
                    window.check_picture();
                    EXPECT_EQ(window.take_log(), "")
                        << name(type) << " " << static_cast<int>(way) << touch << at_once;
                    if (window.context.find(handle) != nullptr) {
                        EXPECT_FALSE(node->has_state(State::pressed));
                        // It can be used again.
                        around->set(Prop::visible, Value::boolean(true));
                        node->set(Prop::visible, Value::boolean(true));
                        node->set(Prop::enabled, Value::boolean(true));
                        window.settle();
                        window.click(40, 20);
                        EXPECT_NE(window.take_log(), "") << name(type);
                    }
                }
            }
        }
    }
}

TEST(Input, GoingAwayEndsADrag) {
    for (const Going way : {Going::hidden, Going::around_hidden, Going::fading}) {
        Window window;
        Node *around = box_at(window, 0, 0, 100, 60, "around");
        Node *node = box_at(window, 0, 0, 40, 40, "node", around);
        std::string seen;
        node->set(Prop::on_drag, window.on([&](Node &, const Event &event) {
            seen += event.phase == Event::Phase::start  ? "start "
                    : event.phase == Event::Phase::move ? "move "
                                                        : "end ";
            return true;
        }));
        window.frame();
        window.move(10, 10);
        window.button(true);
        window.move(30, 10);
        take_away(*node, *around, way);
        // Handlers never run in the middle of a change.
        EXPECT_EQ(seen, "start move ");
        window.frame();
        EXPECT_EQ(seen, "start move end ");
        window.move(50, 10);
        window.button(false);
        window.settle();
        EXPECT_EQ(seen, "start move end ");
    }
}

TEST(Input, HandlersMayHideWhatIsPressed) {
    for (const Prop prop : {Prop::on_enter, Prop::on_press, Prop::on_release, Prop::on_click,
                            Prop::on_drag, Prop::on_focus, Prop::on_change, Prop::on_key,
                            Prop::on_blur, Prop::on_scroll, Prop::on_long_press}) {
        for (const Type type :
             {Type::box, Type::entry, Type::slider, Type::switch_, Type::scroll}) {
            for (const Button button : {Button::left, Button::middle}) {
                Window window;
                window.primary = "pasted";
                Node *around = box_at(window, 0, 0, 100, 60, "around");
                Node *node = box_at(window, 0, 0, 80, 40, "node", around, type);
                node->set(prop, window.on([&](Node &, const Event &) {
                    around->set(Prop::visible, Value::boolean(false));
                    return false;
                }));
                node->set(Prop::focusable, Value::boolean(true));
                window.frame();
                window.move(10, 10);
                window.button(true, button);
                window.move(30, 20);
                window.move(50, 10);
                window.now += 1s;
                window.wake();
                window.button(false, button);
                window.type("a");
                window.key(Key::left);
                window.key(Key::enter);
                window.tree.pointer_scroll({.delta = {0, 5}, .notches = {}}, {}, window.now);
                window.click(12, 12);
                window.settle();
                window.check_picture();
            }
        }
    }
}

TEST(Input, HidingTakesTheFocusAway) {
    for (const bool removes : {false, true}) {
        Window window;
        Node *around = box_at(window, 0, 0, 100, 60, "around");
        Node *entry = box_at(window, 0, 0, 80, 40, "entry", around, Type::entry);
        entry->set(Prop::on_blur, window.on([&](Node &, const Event &) {
            window.log.emplace_back("blur");
            if (removes) {
                around->remove();
            }
            return true;
        }));
        window.frame();
        entry->focus();
        window.settle();
        around->set(Prop::visible, Value::boolean(false));
        EXPECT_EQ(window.tree.focused(), nullptr);
        EXPECT_EQ(window.take_log(), "");
        window.settle();
        EXPECT_EQ(window.take_log(), "blur");
        window.type("a");
        window.settle();
        window.check_picture();
        EXPECT_EQ(window.context.node_count(), removes ? 1U : 3U);
    }
}

// The window may not get another frame before the time has come.
TEST(Input, HiddenElementsShowNoTooltip) {
    Window window;
    Node *node = box_at(window, 0, 0, 40, 40, "a");
    node->set(Prop::tooltip, Value::text("Hello"));
    window.frame();
    window.move(10, 10);
    ASSERT_TRUE(window.timer);
    node->set(Prop::visible, Value::boolean(false));
    window.now += 1s;
    window.wake();
    EXPECT_FALSE(window.tooltip);
}

TEST(Input, HiddenTreesIgnoreInput) {
    Window window;
    Node *node = box_at(window, 0, 0, 40, 40, "a");
    node->set(Prop::on_click, window.note());
    node->set(Prop::on_key, window.note());
    window.frame();
    window.move(10, 10);
    window.button(true);
    window.hide();
    window.button(false);
    window.click(10, 10);
    EXPECT_FALSE(window.key(Key::a));
    EXPECT_EQ(window.take_log(), "");
    EXPECT_FALSE(node->has_state(State::hover));
    EXPECT_FALSE(node->has_state(State::pressed));
    EXPECT_FALSE(window.timer);
}

} // namespace
} // namespace minnow::ui
