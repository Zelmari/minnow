#include "support.hpp"

#include <gtest/gtest.h>

#include <limits>

namespace minnow::ui {
namespace {

using namespace test;

paint::Rect box(float x, float y, float width, float height) {
    return {x, y, width, height};
}

paint::Rect content(Window &window, float max_width, float max_height) {
    const paint::Point size = window.tree.content_size(max_width, max_height);
    return {0, 0, size.x, size.y};
}

// Expected boxes are worked out by hand from the CSS flexbox specification.

TEST(Layout, RowPlacesChildrenNextToEachOther) {
    Window window(200, 100);
    Node *row = window.add(Type::row);
    row->set(Prop::gap, px(10));
    row->set(Prop::padding, Value::edges({5, 6, 7, 8}));
    Node *a = window.add(Type::box, row);
    a->set(Prop::width, px(30));
    a->set(Prop::height, px(20));
    Node *b = window.add(Type::box, row);
    b->set(Prop::width, px(40));
    b->set(Prop::min_height, px(10));
    Node *line = window.add(Type::separator, row);
    window.frame();
    EXPECT_EQ(row->box(), box(0, 0, 200, 32));
    EXPECT_EQ(a->box(), box(8, 5, 30, 20));
    // In the middle, except for lines, which are as high as the row.
    EXPECT_EQ(b->box(), box(48, 10, 40, 10));
    EXPECT_EQ(line->box(), box(98, 5, 1, 20));
    row->set(Prop::align, Value::choice(Align::stretch));
    window.frame();
    EXPECT_EQ(b->box(), box(48, 5, 40, 20));
    row->unset(Prop::align);
    b->set(Prop::align_self, Value::choice(Align::stretch));
    window.frame();
    EXPECT_EQ(b->box(), box(48, 5, 40, 20));
}

TEST(Layout, ContainersShrinkWithTheLastChild) {
    Window window;
    for (const Type type : {Type::row, Type::column, Type::box, Type::scroll}) {
        SCOPED_TRACE(std::string(name(type)));
        Node *container = window.add(type);
        for (const bool remove : {false, true}) {
            Node *child = window.add(Type::box, container);
            child->set(Prop::height, px(20));
            window.frame();
            EXPECT_EQ(container->box().height, 20);
            if (remove) {
                child->remove();
            } else {
                child->set(Prop::visible, Value::boolean(false));
            }
            window.frame();
            EXPECT_EQ(container->box().height, 0);
        }
    }
}

TEST(Layout, GrowSharesWhatIsLeft) {
    Window window(200, 100);
    Node *row = window.add(Type::row);
    Node *a = window.add(Type::box, row);
    a->set(Prop::width, px(20));
    a->set(Prop::grow, px(1));
    Node *b = window.add(Type::box, row);
    b->set(Prop::grow, px(3));
    Node *spacer = window.add(Type::spacer, row);
    spacer->set(Prop::grow, px(0));
    window.frame();
    EXPECT_EQ(a->box().width, 65);
    EXPECT_EQ(b->box().width, 135);
    EXPECT_EQ(spacer->box().width, 0);
}

TEST(Layout, ShrinkWorksLikeInABrowser) {
    // Two items of 200 and 300 pixels in 400: they give up 100 in proportion to
    // shrink times size.
    Window window(400, 100);
    Node *row = window.add(Type::row);
    Node *a = window.add(Type::box, row);
    a->set(Prop::width, px(200));
    a->set(Prop::shrink, px(3));
    Node *b = window.add(Type::box, row);
    b->set(Prop::width, px(300));
    window.frame();
    EXPECT_NEAR(a->box().width, 200 - 100 * 600 / 900.0, 0.5);
    EXPECT_NEAR(b->box().width, 300 - 100 * 300 / 900.0, 0.5);
}

TEST(Layout, JustifyAndAlignWorkLikeInABrowser) {
    Window window(100, 40);
    Node *row = window.add(Type::row);
    row->set(Prop::height, px(40));
    row->set(Prop::align, Value::choice(Align::center));
    std::vector<Node *> items;
    for (int i = 0; i < 3; ++i) {
        items.push_back(window.add(Type::box, row));
        items.back()->set(Prop::width, px(10));
        items.back()->set(Prop::height, px(10));
    }
    const auto expect = [&](Justify justify, std::array<float, 3> places) {
        row->set(Prop::justify, Value::choice(justify));
        window.frame();
        for (std::size_t i = 0; i < 3; ++i) {
            EXPECT_EQ(items[i]->box().x, places[i]) << static_cast<int>(justify);
            EXPECT_EQ(items[i]->box().y, 15);
        }
    };
    expect(Justify::start, {0, 10, 20});
    expect(Justify::center, {35, 45, 55});
    expect(Justify::end, {70, 80, 90});
    expect(Justify::space_between, {0, 45, 90});
    expect(Justify::space_around, {12, 45, 78}); // 11.67 and 78.33
    expect(Justify::space_evenly, {18, 45, 73}); // 17.5 and 72.5
    items[1]->set(Prop::align_self, Value::choice(Align::end));
    window.frame();
    EXPECT_EQ(items[1]->box().y, 30);
}

TEST(Layout, WrapPercentAbsoluteAndAutoMargins) {
    Window window(100, 100);
    Node *row = window.add(Type::row);
    row->set(Prop::wrap, Value::boolean(true));
    row->set(Prop::row_gap, px(4));
    row->set(Prop::column_gap, px(10));
    std::vector<Node *> items;
    for (int i = 0; i < 3; ++i) {
        items.push_back(window.add(Type::box, row));
        items.back()->set(Prop::width, Value::percent(40));
        items.back()->set(Prop::height, px(10));
    }
    Node *badge = window.add(Type::box, row);
    badge->set(Prop::position, Value::choice(Position::absolute));
    badge->set(Prop::right, px(2));
    badge->set(Prop::bottom, Value::percent(50));
    badge->set(Prop::width, px(6));
    badge->set(Prop::height, px(6));
    window.frame();
    EXPECT_EQ(row->box().height, 24);
    EXPECT_EQ(items[1]->box(), box(50, 0, 40, 10));
    EXPECT_EQ(items[2]->box(), box(0, 14, 40, 10));
    EXPECT_EQ(badge->box(), box(92, 6, 6, 6));

    Node *bar = window.add(Type::row);
    Node *end = window.add(Type::box, bar);
    end->set(Prop::width, px(10));
    end->set(Prop::margin_left, Value::automatic());
    window.frame();
    EXPECT_EQ(end->box().x, 90);
}

TEST(Layout, SpecificSidesWinWhateverTheOrder) {
    for (const bool first : {false, true}) {
        Window window;
        Node *node = window.add(Type::row);
        if (first) {
            node->set(Prop::padding_left, px(20));
        }
        node->set(Prop::padding, px(4));
        if (!first) {
            node->set(Prop::padding_left, px(20));
        }
        Node *inside = window.add(Type::box, node);
        window.frame();
        EXPECT_EQ(inside->box().x, 20);
        EXPECT_EQ(inside->box().y, 4);
    }
}

TEST(Layout, MinimumMaximumAndAspectRatio) {
    Window window(200, 200);
    Node *a = window.add(Type::box);
    a->set(Prop::width, px(10));
    a->set(Prop::min_width, px(30));
    a->set(Prop::height, px(5));
    Node *b = window.add(Type::box);
    b->set(Prop::max_width, px(50));
    b->set(Prop::height, px(5));
    Node *c = window.add(Type::box);
    c->set(Prop::width, px(30));
    c->set(Prop::aspect_ratio, px(2));
    window.frame();
    EXPECT_EQ(a->box().width, 30);
    EXPECT_EQ(b->box().width, 50);
    EXPECT_EQ(c->box().height, 15);
}

TEST(Layout, BaselineLinesUpTextOfDifferentSizes) {
    Window window;
    Node *row = window.add(Type::row);
    row->set(Prop::align, Value::choice(Align::baseline));
    Node *small = window.add(Type::text, row);
    small->set(Prop::text, Value::text("a"));
    small->set(Prop::size, px(8));
    Node *large = window.add(Type::text, row);
    large->set(Prop::text, Value::text("b"));
    large->set(Prop::size, px(20));
    Node *button = window.add(Type::button, row);
    button->set(Prop::text, Value::text("c"));
    button->set(Prop::size, px(16));
    button->set(Prop::padding, px(2));
    window.frame();
    // The baseline of the fake font is as far down as its size.
    EXPECT_EQ(large->box().y + 20, small->box().y + 8);
    EXPECT_EQ(button->box().y + 2 + 16, large->box().y + 20);
}

TEST(Layout, BoxStacksItsChildrenAndTakesTheLargestSize) {
    Window window(200, 100);
    Node *row = window.add(Type::row);
    row->set(Prop::align, Value::choice(Align::start));
    Node *stack = window.add(Type::box, row);
    stack->set(Prop::padding, px(3));
    stack->set(Prop::align, Value::choice(Align::center));
    stack->set(Prop::justify, Value::choice(Justify::end));
    Node *wide = window.add(Type::box, stack);
    wide->set(Prop::width, px(40));
    wide->set(Prop::height, px(10));
    Node *tall = window.add(Type::box, stack);
    tall->set(Prop::width, px(10));
    tall->set(Prop::height, px(30));
    Node *badge = window.add(Type::box, stack);
    badge->set(Prop::position, Value::choice(Position::absolute));
    badge->set(Prop::top, px(0));
    badge->set(Prop::right, px(0));
    badge->set(Prop::width, px(5));
    badge->set(Prop::height, px(5));
    window.frame();
    EXPECT_EQ(stack->box(), box(0, 0, 46, 36));
    EXPECT_EQ(wide->box(), box(3, 23, 40, 10));
    EXPECT_EQ(tall->box(), box(18, 3, 10, 30));
    EXPECT_EQ(badge->box(), box(41, 0, 5, 5));

    // A change deep inside reaches the box and what is around it.
    Node *inner = window.add(Type::text, tall);
    tall->unset(Prop::width);
    inner->set(Prop::size, px(10));
    inner->set(Prop::text, Value::text("0123456789abcdef"));
    window.frame();
    EXPECT_EQ(tall->box().width, 80);
    EXPECT_EQ(stack->box().width, 86);
    inner->set(Prop::text, Value::text("0123"));
    window.frame();
    EXPECT_EQ(stack->box().width, 46);
    tall->remove();
    window.frame();
    EXPECT_EQ(stack->box(), box(0, 0, 46, 16));
    window.check_picture();
}

TEST(Layout, StackLimitsItsChildrenLikeAColumn) {
    Window window(100, 100);
    Node *stack = window.add(Type::box);
    window.add(Type::box, stack)->set(Prop::height, px(20));
    Node *text = window.add(Type::text, stack);
    text->set(Prop::size, px(10));
    text->set(Prop::wrap, Value::boolean(true));
    text->set(Prop::text, Value::text("aaaa bbbb cccc dddd eeee ffff"));
    window.frame();
    // 100 pixels fit 20 letters, so it needs two lines.
    EXPECT_EQ(stack->box().height, 25);
    window.tree.resize(60, 100, 1);
    window.frame();
    EXPECT_EQ(stack->box().height, 38); // 37.5: three lines
    EXPECT_EQ(text->box().width, 60);
}

TEST(Layout, TextIsShortenedWhenThereIsNoRoom) {
    Window window(100, 40);
    Node *row = window.add(Type::row);
    Node *icon = window.add(Type::icon, row);
    Node *title = window.add(Type::text, row);
    title->set(Prop::size, px(10));
    title->set(Prop::text, Value::text("a title that is far too long for this"));
    Node *button = window.add(Type::button, row);
    button->set(Prop::text, Value::text("ok"));
    button->set(Prop::size, px(10));
    button->set(Prop::shrink, px(0));
    window.frame();
    EXPECT_EQ(icon->box().width, 16);
    EXPECT_EQ(button->box(), box(90, 2, 10, 13));
    EXPECT_EQ(title->box(), box(16, 2, 74, 13));
}

// A title in the middle of a bar, between sides of different widths.
TEST(Layout, SidesThatDoNotShrinkKeepTheirContent) {
    Window window(400, 40);
    Node *row = window.add(Type::row);
    std::array<Node *, 2> sides{};
    const auto side = [&](std::size_t i, float width) {
        sides[i] = window.add(Type::row, row);
        sides[i]->set(Prop::grow, px(1));
        sides[i]->set(Prop::basis, px(0));
        sides[i]->set(Prop::shrink, px(0));
        Node *inside = window.add(Type::box, sides[i]);
        inside->set(Prop::width, px(width));
        inside->set(Prop::height, px(10));
    };
    side(0, 40);
    Node *title = window.add(Type::text, row);
    title->set(Prop::size, px(10));
    side(1, 120);
    const auto expect = [&](std::size_t letters, float left, float middle, float right) {
        title->set(Prop::text, Value::text(std::string(letters, 'a')));
        window.frame();
        EXPECT_EQ(sides[0]->box().width, left) << letters;
        EXPECT_EQ(title->box().x, left) << letters;
        EXPECT_EQ(title->box().width, middle) << letters;
        EXPECT_EQ(sides[1]->box().x, left + middle) << letters;
        EXPECT_EQ(sides[1]->box().width, right) << letters;
    };
    expect(0, 200, 0, 200);
    expect(20, 150, 100, 150);
    expect(32, 120, 160, 120); // the last one that fits in the middle
    expect(40, 80, 200, 120);  // moves aside
    expect(48, 40, 240, 120);
    expect(90, 40, 240, 120); // gets shorter
    expect(4, 190, 20, 190);
    window.check_picture();

    // The most and the least that they may have count as well.
    sides[1]->set(Prop::max_width, px(100));
    expect(40, 100, 200, 100);
    expect(10, 250, 50, 100);
    sides[1]->unset(Prop::max_width);
    sides[0]->set(Prop::min_width, px(60));
    expect(90, 60, 220, 120);
    // With gaps, margins and padding.
    sides[0]->unset(Prop::min_width);
    row->set(Prop::gap, px(5));
    row->set(Prop::padding, px(3));
    title->set(Prop::margin, Value::edges({0, 2, 0, 2}));
    title->set(Prop::text, Value::text(std::string(90, 'a')));
    window.frame();
    EXPECT_EQ(sides[0]->box().width, 40);
    EXPECT_EQ(title->box().x, 50);
    EXPECT_EQ(title->box().width, 220);
    EXPECT_EQ(sides[1]->box().x, 277);
    // If they are allowed to shrink, they only get their share.
    sides[0]->set(Prop::shrink, px(1));
    window.frame();
    EXPECT_EQ(sides[0]->box().width, 0);
    EXPECT_EQ(sides[1]->box().width, 120);
}

TEST(Layout, WhatScrollsOnlyTakesItsShare) {
    Window window(100, 100);
    Node *column = window.add(Type::column);
    column->set(Prop::height, px(100));
    std::vector<Node *> parts;
    for (const Type type : {Type::scroll, Type::list}) {
        parts.push_back(window.add(type, column));
        parts.back()->set(Prop::grow, px(1));
        parts.back()->set(Prop::basis, px(0));
        parts.back()->set(Prop::shrink, px(0));
    }
    window.add(Type::box, parts[0])->set(Prop::height, px(500));
    parts[1]->set(Prop::count, px(100));
    parts[1]->set(Prop::row_height, px(20));
    window.frame();
    EXPECT_EQ(parts[0]->box().height, 50);
    EXPECT_EQ(parts[1]->box().height, 50);
}

TEST(Layout, SidesThatDoNotShrinkWorkInAColumn) {
    Window window(100, 100);
    Node *column = window.add(Type::column);
    column->set(Prop::height, px(100));
    std::vector<Node *> parts;
    for (const float height : {20.F, 70.F, 10.F}) {
        parts.push_back(window.add(Type::column, column));
        parts.back()->set(Prop::grow, px(1));
        parts.back()->set(Prop::basis, px(0));
        parts.back()->set(Prop::shrink, px(0));
        Node *inside = window.add(Type::box, parts.back());
        inside->set(Prop::height, px(height));
        inside->set(Prop::shrink, px(0));
    }
    // 100 / 3 is enough for the last one, but not after the others are done.
    window.frame();
    EXPECT_EQ(parts[0]->box().height, 20);
    EXPECT_EQ(parts[1]->box().height, 70);
    EXPECT_EQ(parts[2]->box().height, 10);
    column->set(Prop::height, px(104));
    window.tree.resize(100, 200, 1);
    window.frame();
    EXPECT_EQ(parts[0]->box().height, 20);
    EXPECT_EQ(parts[1]->box().height, 70);
    EXPECT_EQ(parts[2]->box().height, 14);
}

// Pictures do not shrink by themselves, but nobody expects a photo to push
// everything else away.
TEST(Layout, PicturesTakeEqualShares) {
    Window window(100, 40);
    window.pictures.natural = {300, 20};
    Node *row = window.add(Type::row);
    std::vector<Node *> pictures;
    for (int i = 0; i < 2; ++i) {
        pictures.push_back(window.add(Type::image, row));
        pictures.back()->set(Prop::source, Value::text("photo.png"));
        pictures.back()->set(Prop::grow, px(1));
        pictures.back()->set(Prop::basis, px(0));
    }
    window.frame();
    window.frame();
    EXPECT_EQ(pictures[0]->box().width, 50);
    EXPECT_EQ(pictures[1]->box().width, 50);
}

TEST(Layout, ARowWithoutHeightDoesNotChangeWidths) {
    Window window(400, 40);
    Node *row = window.add(Type::row);
    Node *flat = window.add(Type::row, row);
    Node *block = window.add(Type::row, flat);
    block->set(Prop::padding, Value::edges({0, 3, 0, 3}));
    Node *label = window.add(Type::text, block);
    label->set(Prop::size, px(10));
    label->set(Prop::text, Value::text("abcd"));
    Node *title = window.add(Type::text, row);
    title->set(Prop::size, px(10));
    title->set(Prop::text, Value::text("a title"));
    for (const float height : {20.F, 0.F, 1.F}) {
        flat->set(Prop::height, px(height));
        window.frame();
        EXPECT_EQ(flat->box().width, 26) << height;
        EXPECT_EQ(block->box().width, 26) << height;
        EXPECT_EQ(title->box().x, 26) << height;
        EXPECT_EQ(title->box().width, 35) << height;
    }
}

TEST(Layout, HiddenElementsTakeNoRoomAndNoLayout) {
    Window window;
    Node *row = window.add(Type::row);
    Node *a = window.add(Type::box, row);
    a->set(Prop::width, px(10));
    Node *b = window.add(Type::text, row);
    b->set(Prop::text, Value::text("b"));
    a->set(Prop::visible, Value::boolean(false));
    window.frame();
    EXPECT_EQ(a->box(), box(0, 0, 0, 0));
    EXPECT_FALSE(a->shown());
    EXPECT_EQ(b->box().x, 0);
    a->set(Prop::visible, Value::boolean(true));
    window.frame();
    EXPECT_TRUE(a->shown());
    EXPECT_EQ(b->box().x, 10);
    a->set(Prop::visible, Value::boolean(false));
    window.frame();
    EXPECT_EQ(b->box().x, 0);
    window.check_picture();
}

TEST(Layout, HiddenTreesDoNothing) {
    Window window;
    Node *label = window.add(Type::text);
    label->set(Prop::text, Value::text("a"));
    window.frame();
    window.hide();
    const int layouts = window.text.layouts;
    window.frames_requested = 0;
    label->set(Prop::text, Value::text("something else"));
    window.add(Type::text)->set(Prop::text, Value::text("new"));
    EXPECT_TRUE(window.tree.update(window.now).empty());
    EXPECT_EQ(window.text.layouts, layouts);
    EXPECT_EQ(window.frames_requested, 0);
    window.tree.show();
    EXPECT_EQ(window.frames_requested, 1);
    window.frame();
    EXPECT_EQ(label->box().height, 17); // 16.25
}

// Neighbours touch and lines are equally thick at any scale and any place.
TEST(Layout, FractionalScalesLeaveNoGaps) {
    for (const float scale : {1.F, 1.25F, 1.5F, 1.75F, 2.F, 1.1F, 1.3333334F}) {
        Window window(1000, 60, scale);
        window.tree.root().set(Prop::padding, px(0.3F));
        Node *row = window.add(Type::row);
        row->set(Prop::height, px(20));
        std::vector<Node *> items;
        for (int i = 0; i < 40; ++i) {
            items.push_back(window.add(i % 5 == 4 ? Type::separator : Type::box, row));
            items.back()->set(Prop::shrink, px(0));
            if (i % 5 != 4) {
                items.back()->set(Prop::width, px(7.3F + static_cast<float>(i) * 0.11F));
                items.back()->set(Prop::border_width, px(1));
                items.back()->set(Prop::background, Value::color({200, 0, 0, 255}));
            }
        }
        window.frame();
        const auto pixels = [&](float value) { return value * scale; };
        const auto whole = [&](float value) {
            EXPECT_NEAR(pixels(value), std::round(pixels(value)), 0.01) << scale;
        };
        const float line = std::max(std::floor(scale), 1.F);
        for (std::size_t i = 0; i < items.size(); ++i) {
            const paint::Rect at = items[i]->box();
            whole(at.x);
            whole(at.y);
            whole(at.width);
            whole(at.height);
            if (i != 0) {
                const paint::Rect before = items[i - 1]->box();
                EXPECT_NEAR(before.x + before.width, at.x, 0.001) << scale << " " << i;
            }
            if (items[i]->type() == Type::separator) {
                EXPECT_NEAR(pixels(at.width), line, 0.01);
                EXPECT_GT(at.height, 19);
            }
        }
        ASSERT_FALSE(window.canvas.borders.empty());
        for (const paint::Border &border : window.canvas.borders) {
            EXPECT_EQ(border.width, (paint::Edges{line, line, line, line}));
        }
    }
}

TEST(Layout, ContentSizeFollowsTheContent) {
    Window window(10, 10, 1.5F);
    window.hide();
    Node *column = window.add(Type::column);
    column->set(Prop::padding, px(5));
    Node *text = window.add(Type::text, column);
    text->set(Prop::size, px(10));
    text->set(Prop::wrap, Value::boolean(true));
    text->set(Prop::text, Value::text("aaaa bbbb cccc dddd"));
    // 157.5 and 33.75 real pixels. Text is rounded up to whole ones, and
    // windows to whole logical ones.
    EXPECT_EQ(window.tree.content_size(0, 0).x, 106);
    EXPECT_EQ(window.tree.content_size(0, 0).y, 23);
    const paint::Point narrow = window.tree.content_size(60, 0);
    EXPECT_EQ(narrow.x, 60);
    EXPECT_EQ(narrow.y, 36);
    const int layouts = window.text.layouts;
    window.tree.content_size(60, 0);
    EXPECT_EQ(window.text.layouts, layouts);
    text->set(Prop::text, Value::text("aaaa"));
    EXPECT_EQ(window.tree.content_size(60, 0).x, 30);
    window.tree.resize(45, 36, 1.5F);
    window.tree.show();
    window.frame();
    EXPECT_EQ(text->box(), box(5.3333335F, 5.3333335F, 20, 12.666667F));
}

// A text with several lines is as high as it is going to be at its final width.
TEST(Layout, ContentSizeCountsTheLinesNextToOtherElements) {
    for (const bool shares : {false, true}) {
        Window window(100, 100);
        window.hide();
        Node *row = window.add(Type::row);
        Node *icon = window.add(Type::icon, row);
        icon->set(Prop::size, px(20));
        Node *column = window.add(Type::column, row);
        column->set(Prop::grow, px(1));
        if (shares) {
            column->set(Prop::basis, px(0));
            column->set(Prop::min_width, px(0));
        }
        Node *text = window.add(Type::text, column);
        text->set(Prop::size, px(10));
        text->set(Prop::wrap, Value::boolean(true));
        text->set(Prop::text, Value::text("aaaa bbbb cccc dddd")); // 95 pixels
        Node *button = window.add(Type::button, row);
        button->set(Prop::size, px(10));
        button->set(Prop::shrink, px(0));
        button->set(Prop::text, Value::text("ok"));
        EXPECT_EQ(content(window, 200, 0), box(0, 0, 125, 20)) << shares;
        // 70 pixels are left, which is enough for 14 letters.
        EXPECT_EQ(content(window, 100, 0), box(0, 0, 100, 25)) << shares;
        window.tree.resize(100, 25, 1);
        window.tree.show();
        window.frame();
        EXPECT_EQ(text->box(), box(20, 0, 70, 25)) << shares;
        EXPECT_EQ(button->box().x, 90) << shares;
    }
}

// The same for a row that is not stretched. What cannot shrink sticks out at the
// end, wherever the row puts its elements.
TEST(Layout, RowsShrinkToTheRoomThereIs) {
    Window window(100, 100);
    Node *column = window.add(Type::column);
    column->set(Prop::align, Value::choice(Align::start));
    Node *row = window.add(Type::row, column);
    row->set(Prop::justify, Value::choice(Justify::center));
    Node *square = window.add(Type::box, row);
    square->set(Prop::width, px(80));
    square->set(Prop::height, px(10));
    square->set(Prop::shrink, px(0));
    Node *text = window.add(Type::text, row);
    text->set(Prop::size, px(10));
    text->set(Prop::text, Value::text("a long text"));
    window.frame();
    EXPECT_EQ(row->box(), box(0, 0, 100, 13));
    EXPECT_EQ(text->box().width, 20);
    square->set(Prop::width, px(140));
    window.frame();
    EXPECT_EQ(row->box().width, 140);
    EXPECT_EQ(square->box().x, 0);
}

TEST(Layout, ContentSizeHasRoomForEqualShares) {
    Window window;
    window.hide();
    Node *row = window.add(Type::row);
    row->set(Prop::gap, px(4));
    std::vector<Node *> buttons;
    for (const char *label : {"ab", "abcdef", "abcd"}) {
        buttons.push_back(window.add(Type::button, row));
        buttons.back()->set(Prop::size, px(10));
        buttons.back()->set(Prop::text, Value::text(label));
        buttons.back()->set(Prop::grow, px(1));
        buttons.back()->set(Prop::basis, px(0));
    }
    // Every one is as wide as the widest, however the size is asked for.
    EXPECT_EQ(content(window, 0, 0), box(0, 0, 98, 13));
    EXPECT_EQ(content(window, 500, 500), box(0, 0, 98, 13));
    EXPECT_EQ(content(window, 68, 0), box(0, 0, 68, 13));
    window.tree.resize(98, 13, 1);
    window.tree.show();
    window.frame();
    for (const Node *button : buttons) {
        EXPECT_EQ(button->box().width, 30);
    }
    // The same in a column, in a window that is higher than its content.
    window.tree.resize(98, 60, 1);
    row->set(Prop::align, Value::choice(Align::start));
    Node *column = window.add(Type::column, row);
    std::vector<Node *> parts;
    for (const float height : {5.F, 9.F}) {
        parts.push_back(window.add(Type::box, column));
        parts.back()->set(Prop::grow, px(1));
        parts.back()->set(Prop::basis, px(0));
        window.add(Type::box, parts.back())->set(Prop::height, px(height));
    }
    window.frame();
    EXPECT_EQ(column->box().height, 18);
    EXPECT_EQ(parts[0]->box().height, 9);
    EXPECT_EQ(parts[1]->box().height, 9);
}

TEST(Layout, TheRootCanSayHowLargeItIs) {
    Window window;
    auto &root = window.tree.root();
    window.add(Type::box)->set(Prop::width, px(100));
    root.set(Prop::max_width, px(80));
    root.set(Prop::min_height, px(30));
    EXPECT_EQ(window.tree.content_size(0, 0).x, 80);
    EXPECT_EQ(window.tree.content_size(200, 0).x, 80);
    EXPECT_EQ(window.tree.content_size(60, 0).x, 60) << "there is not more room";
    EXPECT_EQ(window.tree.content_size(0, 0).y, 30);
    root.set(Prop::width, Value::percent(25));
    EXPECT_EQ(window.tree.content_size(200, 0).x, 50);
    root.set(Prop::width, px(70));
    EXPECT_EQ(window.tree.content_size(0, 0).x, 70);
}

TEST(Layout, OnlyWhatChangedIsMeasured) {
    Window window(400, 40);
    Node *row = window.add(Type::row);
    std::vector<Node *> labels;
    for (int i = 0; i < 20; ++i) {
        labels.push_back(window.add(Type::text, row));
        labels.back()->set(Prop::text, Value::text("label"));
        labels.back()->set(Prop::size, px(4));
    }
    window.frame();
    labels[3]->set(Prop::text, Value::text("other"));
    const Damage &damage = window.frame();
    EXPECT_EQ(window.measured, 1);
    ASSERT_EQ(damage.areas().size(), 1U);
    EXPECT_EQ(damage.areas()[0], (paint::Area{30, 0, 10, 5}));
    window.check_picture();

    // A longer text moves the ones after it, but not the ones before.
    labels[3]->set(Prop::text, Value::text("longer"));
    const Damage &moved = window.frame();
    EXPECT_LE(window.measured, 2);
    ASSERT_EQ(moved.areas().size(), 1U);
    EXPECT_EQ(moved.areas()[0], (paint::Area{30, 0, 172, 5}));
    window.check_picture();

    window.frame_wanted = false;
    labels[3]->set(Prop::text, Value::text("longer"));
    EXPECT_FALSE(window.frame_wanted);
}

TEST(Layout, SurvivesNonsense) {
    Window window(100, 100, 1.25F);
    const float infinite = std::numeric_limits<float>::infinity();
    const float nan = std::numeric_limits<float>::quiet_NaN();
    Node *node = window.add(Type::row);
    EXPECT_FALSE(node->set(Prop::width, px(nan)));
    EXPECT_FALSE(node->set(Prop::width, px(infinite)));
    EXPECT_FALSE(node->set(Prop::padding, Value::edges({1, nan, 2, 3})));
    EXPECT_FALSE(node->set(Prop::width, Value::text("wide")));
    EXPECT_FALSE(node->set(Prop::text, Value::text("rows have no text")));
    EXPECT_FALSE(node->set(Prop::align, Value::choice(200U)));
    EXPECT_FALSE(node->set(Prop::hover, px(1)));
    EXPECT_TRUE(node->set(Prop::width, px(1e30F)));
    EXPECT_EQ(node->get(Prop::width).number(), 32768);
    EXPECT_TRUE(node->set(Prop::padding, px(-5)));
    EXPECT_EQ(node->get(Prop::padding).number(), 0);
    EXPECT_TRUE(node->set(Prop::margin, px(-1e30F)));
    for (int i = 0; i < 5; ++i) {
        Node *child = window.add(Type::text, node);
        child->set(Prop::text, Value::text("\xff\xfe\xc3(\xe2\x82"));
        child->set(Prop::size, px(1e9F));
        child->set(Prop::grow, px(1e9F));
        child->set(Prop::aspect_ratio, px(1e-9F));
        child->set(Prop::width, Value::percent(1e9F));
        child->set(Prop::radius, px(1e9F));
        child->set(Prop::background, Value::color({1, 2, 3, 4}));
    }
    window.frame();
    window.tree.resize(-5, 1 << 30, nan);
    window.tree.resize(0, 0, 0);
    window.frame();
    window.tree.resize(100, 100, 1);
    window.frame();
    window.tree.content_size(nan, -infinite);
    window.frame();
    EXPECT_FALSE(window.tree.dump().empty());
}

TEST(Layout, RoomAroundTheRoot) {
    Window window(120, 80, 2);
    Node &root = window.tree.root();
    root.set(Prop::background, Value::color({255, 0, 0, 255}));
    window.frame();
    window.tree.resize(120, 80, 2, {4, 6, 8, 10});
    window.frame();
    EXPECT_EQ(root.box(), (paint::Rect{5, 2, 52, 34}));
    window.check_picture();
    // Less than nothing is left.
    window.tree.resize(120, 80, 2, {60, 100, 60, 100});
    window.frame();
    EXPECT_EQ(root.box().width, 0);
    EXPECT_EQ(root.box().height, 0);
    window.check_picture();
}

TEST(Layout, ShadowsReachOutOfTheRoot) {
    Window window;
    Node &root = window.tree.root();
    EXPECT_EQ(window.tree.shadow_reach(), paint::Edges{});
    const auto reach = [&](std::vector<paint::Shadow> shadows) {
        root.set(Prop::shadow, Value::shadows(shadows));
        return window.tree.shadow_reach();
    };
    const paint::Color black{0, 0, 0, 255};
    EXPECT_EQ(reach({{.x = 3, .y = 5, .color = black}}), (paint::Edges{0, 4, 6, 0}));
    EXPECT_EQ(reach({{.spread = 4, .color = black}, {.x = -9, .color = black}}),
              (paint::Edges{5, 5, 5, 10}));
    EXPECT_EQ(reach({{.x = 1, .spread = -20, .color = black}}), paint::Edges{});
    EXPECT_EQ(reach({{.blur = 20, .color = black}}), (paint::Edges{31, 31, 31, 31}));
    EXPECT_EQ(reach({{.blur = 20, .color = black, .inside = true}}), paint::Edges{});
}

TEST(Layout, DeepTreesWork) {
    Window window;
    Node *node = &window.tree.root();
    for (int i = 0; i < 200; ++i) {
        node = window.add(i % 3 == 0 ? Type::box : i % 3 == 1 ? Type::row : Type::column, node);
        node->set(Prop::padding, px(0.5F));
    }
    window.add(Type::text, node)->set(Prop::text, Value::text("deep"));
    window.frame();
    window.check_picture();
}

TEST(Layout, EndlessTreesAreRefused) {
    Window window;
    // From the outside in.
    Node *node = &window.tree.root();
    std::size_t depth = 1;
    while (Node *next = window.add(Type::box, node)) {
        node = next;
        ASSERT_LT(++depth, 10000U);
    }
    EXPECT_EQ(depth, max_depth);
    // From the inside out.
    NodePtr inner = window.context.create(Type::box);
    for (depth = 1; depth < 10000; ++depth) {
        NodePtr outer = window.context.create(Type::box);
        if (outer->append(std::move(inner)) == nullptr) {
            break;
        }
        inner = std::move(outer);
    }
    EXPECT_EQ(depth, max_depth);
    window.frame();
}

} // namespace
} // namespace minnow::ui
