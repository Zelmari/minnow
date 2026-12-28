#include "support.hpp"

#include <gtest/gtest.h>

namespace minnow::ui {
namespace {

using namespace test;

struct Box {
    explicit Box(float transition = 0.1F) : window(200, 100) {
        node = window.add(Type::box);
        node->set(Prop::width, px(40));
        node->set(Prop::height, px(20));
        node->set(Prop::align_self, Value::choice(Align::start));
        node->set(Prop::background, Value::color({200, 0, 0, 255}));
        if (transition > 0) {
            Transition all;
            all.duration = transition;
            all.easing = easing::linear;
            node->set(Prop::transition, Value::transitions({&all, 1}));
        }
        window.frame();
    }
    Window window;
    Node *node;
};

TEST(Animate, GoesFromOneValueToTheOtherAndRests) {
    Box box;
    Window &window = box.window;
    EXPECT_FALSE(window.frame_wanted);
    box.node->set(Prop::background, Value::color({0, 200, 0, 255}));
    window.frame(); // time starts here
    EXPECT_EQ(box.node->get(Prop::background).color(), (paint::Color{200, 0, 0, 255}));
    window.frame(50ms);
    EXPECT_EQ(box.node->get(Prop::background).color(), (paint::Color{100, 100, 0, 255}));
    EXPECT_EQ(box.node->target(Prop::background).color(), (paint::Color{0, 200, 0, 255}));
    window.check_picture();
    EXPECT_TRUE(window.frame_wanted);
    window.frame(50ms);
    EXPECT_EQ(box.node->get(Prop::background).color(), (paint::Color{0, 200, 0, 255}));
    window.check_picture();
    // Nothing moves any more, so nothing asks for a frame or a timer.
    EXPECT_FALSE(window.frame_wanted);
    EXPECT_FALSE(window.timer);
    EXPECT_TRUE(window.tree.update(window.now + 1s).empty());
    EXPECT_FALSE(window.frame_wanted);
}

TEST(Animate, TurnsAroundFromWhereItIs) {
    Box box;
    Window &window = box.window;
    box.node->set(Prop::width, px(140));
    window.frame();
    window.frame(50ms);
    EXPECT_EQ(box.node->box().width, 90);
    box.node->set(Prop::width, px(40));
    window.frame();
    EXPECT_EQ(box.node->box().width, 90);
    window.frame(50ms);
    EXPECT_EQ(box.node->box().width, 65);
    window.settle();
    EXPECT_EQ(box.node->box().width, 40);
    window.check_picture();
}

TEST(Animate, OnlyChosenProperties) {
    Box box(0);
    Window &window = box.window;
    Transition slow;
    slow.all = false;
    slow.prop = Prop::width;
    slow.duration = 0.2F;
    slow.delay = 0.1F;
    slow.easing = easing::linear;
    box.node->set(Prop::transition, Value::transitions({&slow, 1}));
    box.node->set(Prop::width, px(140));
    box.node->set(Prop::height, px(50));
    window.frame();
    EXPECT_EQ(box.node->box().height, 50);
    EXPECT_EQ(box.node->box().width, 40);
    window.frame(100ms);
    EXPECT_EQ(box.node->box().width, 40);
    window.frame(100ms);
    EXPECT_EQ(box.node->box().width, 90);
    window.settle();
    EXPECT_EQ(box.node->box().width, 140);
}

TEST(Animate, StatesUseIt) {
    Box box;
    Window &window = box.window;
    box.node->set(Prop::background, Value::color({0, 0, 0, 255}), State::hover);
    window.move(10, 10);
    window.frame();
    window.frame(50ms);
    EXPECT_EQ(box.node->get(Prop::background).color(), (paint::Color{100, 0, 0, 255}));
    window.settle();
    EXPECT_EQ(box.node->get(Prop::background).color(), (paint::Color{0, 0, 0, 255}));
    window.tree.pointer_leave();
    window.settle();
    EXPECT_EQ(box.node->get(Prop::background).color(), (paint::Color{200, 0, 0, 255}));
}

TEST(Animate, SizeToTheContent) {
    Box box;
    Window &window = box.window;
    window.add(Type::box, box.node)->set(Prop::height, px(80));
    window.settle();
    box.node->set(Prop::height, Value::automatic());
    window.frame();
    window.frame(50ms);
    EXPECT_EQ(box.node->box().height, 50);
    window.settle();
    EXPECT_EQ(box.node->box().height, 80);
    box.node->set(Prop::height, px(0));
    window.frame();
    window.frame(50ms);
    EXPECT_EQ(box.node->box().height, 40);
    window.settle();
    EXPECT_EQ(box.node->box().height, 0);
    window.check_picture();
}

TEST(Animate, ReducedMotionJumps) {
    Box box;
    Window &window = box.window;
    box.node->set(Prop::width, px(140));
    window.frame();
    window.context.set_reduced_motion(true);
    window.settle();
    EXPECT_EQ(box.node->box().width, 140);
    box.node->set(Prop::width, px(40));
    window.frame();
    EXPECT_EQ(box.node->box().width, 40);
    EXPECT_FALSE(window.frame_wanted);
    box.node->set(Prop::opacity, px(0), State::leave);
    box.node->remove();
    window.frame();
    EXPECT_FALSE(window.frame_wanted);
    window.check_picture();
}

TEST(Animate, HiddenWindowsDoNotMove) {
    Box box;
    Window &window = box.window;
    box.node->set(Prop::width, px(140));
    window.frame();
    window.hide();
    EXPECT_EQ(box.node->get(Prop::width).number(), 140);
    box.node->set(Prop::width, px(40));
    EXPECT_FALSE(window.frame_wanted);
    window.tree.update(window.now + 1s);
    EXPECT_FALSE(window.frame_wanted);
}

TEST(Animate, EnteringAndLeaving) {
    Box box;
    Window &window = box.window;
    Node *node = window.add(Type::box);
    node->set(Prop::height, px(20));
    node->set(Prop::background, Value::color({0, 0, 200, 255}));
    node->set(Prop::opacity, px(0), State::enter);
    node->set(Prop::translate_x, px(-10), State::enter);
    node->set(Prop::opacity, px(0), State::leave);
    window.frame();
    EXPECT_EQ(node->get(Prop::opacity).number(), 0);
    EXPECT_EQ(node->box().x, -10);
    window.frame();
    window.frame(100ms); // the usual time is 0.2 s
    EXPECT_GT(node->get(Prop::opacity).number(), 0.4F);
    EXPECT_LT(node->get(Prop::opacity).number(), 1);
    window.check_picture();
    window.settle();
    EXPECT_EQ(node->get(Prop::opacity).number(), 1);
    EXPECT_EQ(node->box().x, 0);

    const Handle handle = node->handle();
    const std::size_t count = window.context.node_count();
    node->remove();
    // It can still be seen, but it is no longer there for anyone else.
    EXPECT_EQ(window.context.find(handle), nullptr);
    EXPECT_EQ(window.tree.root().child_count(), 1U);
    EXPECT_EQ(window.tree.hit({10, 30}), nullptr);
    window.frame();
    window.frame(100ms);
    EXPECT_GT(window.canvas.at(10, 30).alpha, 0);
    window.check_picture();
    window.settle();
    EXPECT_EQ(window.canvas.at(10, 30).alpha, 0);
    EXPECT_EQ(window.context.node_count(), count - 1);
    window.check_picture();
}

// Such as a pointer that crosses an element between two frames.
TEST(Animate, StoppedTransitionDoesNotKeepARemovedElement) {
    Box box;
    Window &window = box.window;
    ASSERT_EQ(window.canvas.at(10, 10).alpha, 255);
    box.node->set(Prop::background, Value::color({0, 0, 200, 255}), State::hover);
    window.move(10, 10);
    window.tree.pointer_leave();
    // Nothing to see when it leaves: it looks the same.
    box.node->set(Prop::opacity, px(1), State::leave);
    box.node->remove();
    window.settle();
    window.check_picture();
    EXPECT_EQ(window.canvas.at(10, 10).alpha, 0);
}

// While it still fades in, leaving can begin where it ends.
TEST(Animate, LeavingInTheFirstFramesEnds) {
    enum class Way : std::uint8_t { removed, hidden, closed };
    for (const Way way : {Way::removed, Way::hidden, Way::closed}) {
        for (int frames = 0; frames < 4; ++frames) {
            Window window;
            Node *first = window.add(Type::box);
            first->set(Prop::height, px(30));
            Node *next = window.add(Type::box);
            next->set(Prop::height, px(10));
            Node &leaves = way == Way::closed ? window.tree.root() : *first;
            Transition all;
            all.duration = 0.1F;
            leaves.set(Prop::transition, Value::transitions({&all, 1}));
            leaves.set(Prop::opacity, px(0), State::enter);
            leaves.set(Prop::opacity, px(0), State::leave);
            for (int i = 0; i < frames; ++i) {
                window.frame(16ms);
            }
            if (way == Way::closed) {
                window.tree.close();
                window.settle();
                EXPECT_EQ(window.times_closed, 1) << frames;
                continue;
            }
            way == Way::removed ? first->remove()
                                : void(first->set(Prop::visible, Value::boolean(false)));
            window.settle();
            window.check_picture();
            EXPECT_EQ(next->box().y, 0) << frames;
        }
    }
}

TEST(Animate, CurvesThatGoTooFarStayInRange) {
    Box box(0);
    Window &window = box.window;
    Transition back;
    back.duration = 0.3F;
    back.easing = {0.34F, 1.56F, 0.64F, 1};
    box.node->set(Prop::transition, Value::transitions({&back, 1}));
    box.node->set(Prop::padding, px(40));
    box.node->set(Prop::opacity, px(0));
    window.settle();
    box.node->set(Prop::padding, px(0));
    box.node->set(Prop::opacity, px(1));
    box.node->set(Prop::width, px(80));
    float widest = 0;
    for (int i = 0; i < 25; ++i) {
        window.frame(16ms);
        window.check_picture();
        EXPECT_GE(box.node->get(Prop::padding).edges().left, 0);
        EXPECT_LE(box.node->get(Prop::opacity).number(), 1);
        widest = std::max(widest, box.node->get(Prop::width).number());
    }
    EXPECT_GT(widest, 81) << "where it can, it still goes too far";
}

TEST(Animate, ParentGoesWhileAChildFadesOut) {
    Box box;
    Window &window = box.window;
    Node *child = window.add(Type::box, box.node);
    child->set(Prop::height, px(5));
    child->set(Prop::opacity, px(0), State::leave);
    window.settle();
    const std::size_t count = window.context.node_count();
    child->remove();
    window.frame(16ms);
    box.node->set(Prop::visible, Value::boolean(false));
    window.frame(16ms);
    box.node->remove();
    window.settle();
    EXPECT_EQ(window.context.node_count(), count - 2);

    // And at once, without a frame in between.
    Node *parent = window.add(Type::box);
    child = window.add(Type::box, parent);
    child->set(Prop::height, px(5));
    child->set(Prop::opacity, px(0), State::leave);
    window.settle();
    child->remove();
    parent->set(Prop::visible, Value::boolean(false));
    parent->remove();
    window.settle();
    EXPECT_EQ(window.context.node_count(), count - 2);
    window.check_picture();
}

TEST(Animate, NothingThatFadesOutComesBackWithTheWindow) {
    Box box;
    Window &window = box.window;
    Node *gone = window.add(Type::box);
    Node *inside = window.add(Type::box, gone);
    Node *hidden = window.add(Type::box);
    for (Node *node : {gone, inside, hidden}) {
        node->set(Prop::height, px(20));
        node->set(Prop::background, Value::color({0, 0, 200, 255}));
        node->set(Prop::opacity, px(0), State::leave);
    }
    window.settle();
    const std::size_t count = window.context.node_count();
    inside->remove();
    gone->remove();
    hidden->set(Prop::visible, Value::boolean(false));
    window.frame(16ms);
    window.frame(16ms);
    window.hide();
    EXPECT_EQ(window.context.node_count(), count - 2);
    window.tree.show();
    window.settle();
    EXPECT_FALSE(hidden->shown());
    EXPECT_EQ(window.canvas.at(10, 30).alpha, 0);
    EXPECT_EQ(window.canvas.at(10, 50).alpha, 0);
    window.check_picture();
    // It can still be shown again.
    hidden->set(Prop::visible, Value::boolean(true));
    window.settle();
    EXPECT_EQ(window.canvas.at(10, 30).alpha, 255);
}

TEST(Animate, HidingFadesOutAndCanTurnAround) {
    Box box(0);
    Window &window = box.window;
    box.node->set(Prop::opacity, px(0), State::leave);
    box.node->set(Prop::visible, Value::boolean(false));
    window.frame();
    window.frame(100ms);
    const float middle = box.node->get(Prop::opacity).number();
    EXPECT_GT(middle, 0);
    EXPECT_LT(middle, 1);
    box.node->set(Prop::visible, Value::boolean(true));
    window.settle();
    EXPECT_EQ(box.node->get(Prop::opacity).number(), 1);
    EXPECT_EQ(box.node->box().width, 40);
    window.check_picture();
    box.node->set(Prop::visible, Value::boolean(false));
    window.settle();
    EXPECT_EQ(box.node->box().width, 0);
    window.check_picture();
}

TEST(Animate, ClosingAWindow) {
    Box box(0);
    Window &window = box.window;
    box.node->set(Prop::on_click, window.note());
    window.tree.root().set(Prop::opacity, px(0), State::leave);
    window.tree.close();
    window.tree.close();
    EXPECT_EQ(window.times_closed, 0);
    window.click(10, 10);
    EXPECT_FALSE(window.key(Key::tab));
    EXPECT_EQ(window.take_log(), "");
    window.settle();
    EXPECT_EQ(window.times_closed, 1);
    window.hide();
    window.tree.show();
    window.settle();
    EXPECT_EQ(window.tree.root().get(Prop::opacity).number(), 1);
    window.check_picture();
    // Without anything to fade it is closed at once.
    window.tree.root().unset(Prop::opacity, State::leave);
    window.tree.close();
    EXPECT_EQ(window.times_closed, 2);
}

// Both are kept with the element, next to its own values.
TEST(Animate, TheLookOfATooltipIsNeverThatOfItsElement) {
    Window window;
    Node *node = window.add(Type::box);
    node->set(Prop::width, px(50));
    node->set(Prop::height, px(50));
    node->set(Prop::background, Value::color({0, 0, 255, 255}));
    node->set(Prop::background, Value::color({255, 0, 0, 255}), State::tooltip);
    window.frame();
    EXPECT_EQ(window.canvas.at(5, 5), (paint::Color{0, 0, 255, 255}));
    node->set(Prop::transition, Value::transitions(std::array{Transition{
                                    .duration = 1, .delay = 0, .easing = easing::linear}}));
    node->set(Prop::background, Value::color({0, 255, 0, 255}));
    window.frame();
    window.frame(500ms);
    EXPECT_EQ(window.canvas.at(5, 5).red, 0);
    window.settle();
    EXPECT_EQ(window.canvas.at(5, 5), (paint::Color{0, 255, 0, 255}));
    Node *tooltip = window.add(Type::box);
    node->style_tooltip(*tooltip);
    EXPECT_EQ(tooltip->get(Prop::background).color(), (paint::Color{255, 0, 0, 255}));
}

} // namespace
} // namespace minnow::ui
