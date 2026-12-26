#include "base/limits.hpp"
#include "support.hpp"

#include <gtest/gtest.h>

#include <limits>
#include <set>

namespace minnow::ui {
namespace {

using namespace test;

struct Area {
    explicit Area(Type type, float scale = 1) : window(100, 100, scale) {
        node = window.add(type);
        node->set(Prop::height, px(60));
        node->set(Prop::width, px(60));
    }
    Window window;
    Node *node;
};

TEST(Scroll, ContentKeepsItsSizeAndMovesByWholePixels) {
    Area area(Type::scroll, 1.25F);
    Window &window = area.window;
    std::vector<Node *> items;
    for (int i = 0; i < 10; ++i) {
        items.push_back(window.add(Type::box, area.node));
        items.back()->set(Prop::height, px(20));
        items.back()->set(Prop::background,
                          Value::color({static_cast<std::uint8_t>(i * 20), 0, 0, 255}));
    }
    window.frame();
    EXPECT_EQ(items[9]->box().y, 180);
    area.node->scroll_to(30.3);
    window.frame();
    window.check_picture();
    for (const Node *item : items) {
        const float y = item->box().y * 1.25F;
        EXPECT_NEAR(y, std::round(y), 1e-3);
        EXPECT_NEAR(item->box().height, 20, 1e-3);
    }
    area.node->scroll_to(1e9);
    EXPECT_EQ(area.node->scroll_position(), 140);
    area.node->scroll_to(-5);
    EXPECT_EQ(area.node->scroll_position(), 0);
    area.node->scroll_to(std::numeric_limits<double>::quiet_NaN());
    EXPECT_EQ(area.node->scroll_position(), 0);
    // Shorter content pulls it back.
    area.node->scroll_to(140);
    for (int i = 0; i < 5; ++i) {
        items[static_cast<std::size_t>(i)]->remove();
    }
    window.frame();
    EXPECT_EQ(area.node->scroll_position(), 40);
    window.check_picture();
}

TEST(Scroll, OnlyMovedPartsAreDrawnAndNothingIsMeasured) {
    Area area(Type::scroll);
    Window &window = area.window;
    for (int i = 0; i < 10; ++i) {
        Node *item = window.add(Type::text, area.node);
        item->set(Prop::text, Value::text("item " + std::to_string(i)));
    }
    window.add(Type::text)->set(Prop::text, Value::text("below"));
    window.frame();
    area.node->scroll_to(10);
    const Damage &damage = window.frame();
    EXPECT_EQ(window.measured, 0);
    for (const paint::Area &part : damage.areas()) {
        EXPECT_LE(part.x + part.width, 60);
        EXPECT_LE(part.y + part.height, 60);
    }
    window.check_picture();
}

TEST(Scroll, WheelGlidesAndTouchpadFollows) {
    Area area(Type::scroll);
    Window &window = area.window;
    window.add(Type::box, area.node)->set(Prop::height, px(1000));
    window.frame();
    window.move(10, 10);
    window.tree.pointer_scroll({.delta = {0, 50}, .notches = {0, 1}}, {}, window.now);
    EXPECT_TRUE(window.frame_wanted);
    window.frame();
    window.frame(40ms);
    const float middle = area.node->child(0)->box().y;
    EXPECT_LT(middle, 0);
    EXPECT_GT(middle, -50);
    window.settle();
    EXPECT_EQ(area.node->child(0)->box().y, -50);
    window.tree.pointer_scroll({.delta = {0, 7}, .notches = {}}, {}, window.now);
    window.frame();
    EXPECT_EQ(area.node->child(0)->box().y, -57);
    EXPECT_FALSE(window.frame_wanted);
    window.context.set_reduced_motion(true);
    window.tree.pointer_scroll({.delta = {0, 50}, .notches = {0, 1}}, {}, window.now);
    window.frame();
    EXPECT_EQ(area.node->child(0)->box().y, -107);
}

TEST(Scroll, TheInnerAreaScrollsFirst) {
    Area area(Type::scroll);
    Window &window = area.window;
    Node *inner = window.add(Type::scroll, area.node);
    inner->set(Prop::height, px(40));
    window.add(Type::box, inner)->set(Prop::height, px(50));
    window.add(Type::box, area.node)->set(Prop::height, px(100));
    area.node->set(Prop::on_scroll, window.note());
    window.frame();
    window.move(10, 10);
    const auto scroll = [&](float by) {
        window.tree.pointer_scroll({.delta = {0, by}, .notches = {}}, {}, window.now);
        window.frame();
    };
    scroll(10);
    EXPECT_EQ(inner->scroll_position(), 10);
    EXPECT_EQ(area.node->scroll_position(), 0);
    scroll(10);
    EXPECT_EQ(area.node->scroll_position(), 10);
    EXPECT_EQ(window.take_log(), "");
    // Where there is nothing left to scroll, handlers get it.
    scroll(1000);
    scroll(10);
    EXPECT_EQ(window.take_log(), "on_scroll ");
}

TEST(Scroll, HidingEndsGliding) {
    for (const bool whole_window : {false, true}) {
        Area area(Type::scroll);
        Window &window = area.window;
        window.add(Type::box, area.node)->set(Prop::height, px(500));
        window.settle();
        const auto turn = [&](float by) {
            window.move(20, 20);
            window.tree.pointer_scroll({.delta = {0, by}, .notches = {0, 1}}, {}, window.now);
        };
        turn(200);
        window.frame(16ms);
        window.frame(16ms);
        ASSERT_GT(area.node->child(0)->box().y, -200);
        if (whole_window) {
            window.hide();
            window.tree.show();
        } else {
            area.node->set(Prop::visible, Value::boolean(false));
            window.settle();
            area.node->set(Prop::visible, Value::boolean(true));
        }
        window.settle();
        EXPECT_EQ(area.node->child(0)->box().y, -200);
        turn(-200);
        window.settle();
        EXPECT_EQ(area.node->child(0)->box().y, 0);
        window.check_picture();
    }
}

TEST(Scroll, TooSmallForAScrollbar) {
    for (const bool sideways : {false, true}) {
        for (const float size : {1.F, 3.F, 5.F, 6.F, 20.F}) {
            Area area(Type::scroll);
            Window &window = area.window;
            Node *item = window.add(Type::box, area.node);
            item->set(Prop::width, px(500));
            item->set(Prop::height, px(500));
            item->set(Prop::shrink, px(0));
            area.node->set(Prop::horizontal, Value::boolean(sideways));
            area.node->set(Prop::margin_top, px(20));
            area.node->set(Prop::margin_left, px(20));
            area.node->set(sideways ? Prop::height : Prop::width, px(size));
            window.settle();
            EXPECT_EQ(window.canvas.at(30, 18).alpha, 0) << size;
            EXPECT_EQ(window.canvas.at(18, 30).alpha, 0) << size;
            area.node->set(Prop::margin_top, px(40));
            area.node->set(Prop::margin_left, px(40));
            window.settle();
            window.check_picture();
            area.node->set(sideways ? Prop::width : Prop::height, px(2));
            window.settle();
            window.check_picture();
        }
    }
}

TEST(Scroll, SidewaysAndByItsScrollbar) {
    Area area(Type::scroll);
    Window &window = area.window;
    area.node->set(Prop::horizontal, Value::boolean(true));
    for (int i = 0; i < 4; ++i) {
        window.add(Type::box, area.node)->set(Prop::width, px(60));
    }
    window.frame();
    EXPECT_EQ(area.node->child(3)->box().x, 180);
    window.move(10, 10);
    window.tree.pointer_scroll({.delta = {0, 20}, .notches = {}}, {}, window.now);
    window.frame();
    EXPECT_EQ(area.node->scroll_position(), 20);
    area.node->scroll_to(0);
    window.frame();
    window.move(10, 56);
    window.button(true);
    window.move(500, 56);
    window.button(false);
    window.settle();
    EXPECT_EQ(area.node->scroll_position(), 180);
    window.check_picture();
}

TEST(Scroll, KeyboardFocusIsScrolledIntoView) {
    Area area(Type::scroll);
    Window &window = area.window;
    for (int i = 0; i < 10; ++i) {
        Node *button = window.add(Type::button, area.node);
        button->set(Prop::height, px(20));
        button->set(Prop::on_click, window.note());
    }
    window.frame();
    for (int i = 0; i < 6; ++i) {
        window.key(Key::tab);
        window.settle();
        const paint::Rect box = window.tree.focused()->box();
        EXPECT_GE(box.y, 0);
        EXPECT_LE(box.y + box.height, 60);
    }
    EXPECT_TRUE(window.key(Key::page_down));
    window.settle();
    EXPECT_GT(area.node->scroll_position(), 60);
}

struct Rows : Area {
    explicit Rows(int count, bool varies = false, float scale = 1) : Area(Type::list, scale) {
        node->set(Prop::count, px(static_cast<float>(count)));
        node->set(Prop::row_height, px(10));
        node->set(Prop::row_height_varies, Value::boolean(varies));
        node->set(Prop::on_row, Value::callback(1));
        window.fill = [this](Node &, std::size_t index, Node &row) {
            row.set(Prop::id, Value::text(std::to_string(index)));
            Node *box = row.append(window.context.create(Type::box));
            box->set(Prop::height, px(height(index)));
            box->set(Prop::background,
                     Value::color({static_cast<std::uint8_t>(index * 37), 40, 90, 255}));
        };
        window.frame();
    }
    static float height(std::size_t index) { return 5 + static_cast<float>(index * 7 % 23); }
    // The numbers of the rows that touch the window, checked for gaps.
    std::vector<std::size_t> visible() const {
        std::vector<std::size_t> rows;
        float bottom = 0;
        for (std::size_t i = 0; i < node->child_count(); ++i) {
            const paint::Rect box = node->child(i)->box();
            if (box.y + box.height <= 0 || box.y >= 60) {
                continue;
            }
            if (!rows.empty()) {
                EXPECT_NEAR(box.y, bottom, 1e-3);
            }
            bottom = box.y + box.height;
            rows.push_back(std::stoul(std::string(node->child(i)->get(Prop::id).text())));
            if (rows.size() > 1) {
                EXPECT_EQ(rows.back(), rows[rows.size() - 2] + 1);
            }
        }
        return rows;
    }
};

TEST(List, MakesOnlyTheRowsThatCanBeSeen) {
    Rows rows(100000);
    EXPECT_EQ(rows.visible(), (std::vector<std::size_t>{0, 1, 2, 3, 4, 5}));
    EXPECT_LE(rows.window.rows_filled, 7);
    EXPECT_LE(rows.window.context.node_count(), 30U);
    rows.node->scroll_to(500000);
    rows.window.frame();
    EXPECT_EQ(rows.visible().front(), 50000U);
    EXPECT_LE(rows.window.rows_filled, 14);
    rows.window.check_picture();
    rows.node->scroll_to_row(99999);
    rows.window.frame();
    EXPECT_EQ(rows.visible(), (std::vector<std::size_t>{99994, 99995, 99996, 99997, 99998, 99999}));
    // Back and forth over a few rows makes nothing new.
    rows.window.rows_filled = 0;
    for (int i = 0; i < 20; ++i) {
        rows.node->scroll_to(999000 - i % 2 * 15);
        rows.window.frame();
    }
    EXPECT_LE(rows.window.rows_filled, 20);
    EXPECT_LE(rows.window.context.node_count(), 40U);
    // Row by row, the ones that are far away are freed.
    for (int i = 0; i < 100; ++i) {
        rows.node->scroll_to(500000 + i * 10);
        rows.window.frame();
    }
    EXPECT_LE(rows.window.context.node_count(), 40U);
}

TEST(List, GapMayGoTooFarOnItsWay) {
    Rows rows(100000);
    Transition back;
    back.duration = 0.3F;
    back.easing = {0.34F, 1.56F, 0.64F, 1};
    rows.node->set(Prop::gap, px(400));
    rows.window.settle();
    rows.node->set(Prop::transition, Value::transitions({&back, 1}));
    rows.node->set(Prop::gap, px(0));
    for (int i = 0; i < 25; ++i) {
        rows.window.frame(16ms);
        ASSERT_LE(rows.window.context.node_count(), 40U);
        rows.window.check_picture();
    }
    EXPECT_EQ(rows.visible(), (std::vector<std::size_t>{0, 1, 2, 3, 4, 5}));
}

TEST(List, InsideOfScrollAreasOnlyMakesWhatCanBeSeen) {
    for (const bool varies : {false, true}) {
        for (const float scale : {1.F, 1.25F}) {
            Window window(100, 100, scale);
            Node *outer = window.add(Type::scroll);
            outer->set(Prop::height, px(60));
            Node *area = window.add(Type::scroll, outer);
            window.add(Type::box, area)->set(Prop::height, px(30));
            Node *list = window.add(Type::list, area);
            window.add(Type::box, area)->set(Prop::height, px(30));
            list->set(Prop::count, px(100000));
            list->set(Prop::row_height, px(10));
            list->set(Prop::row_height_varies, Value::boolean(varies));
            list->set(Prop::on_row, Value::callback(1));
            window.fill = [&](Node &, std::size_t index, Node &row) {
                row.set(Prop::id, Value::text(std::to_string(index)));
                Node *box = row.append(window.context.create(Type::box));
                box->set(Prop::height, px(varies ? Rows::height(index) : 10));
                box->set(Prop::background,
                         Value::color({static_cast<std::uint8_t>(index * 37), 40, 90, 255}));
            };
            // No holes between what is on screen, and the first and last row
            // begin and end where the list does.
            const auto check = [&] {
                window.settle();
                ASSERT_LE(window.context.node_count(), 60U);
                const paint::Rect all = list->box();
                float bottom = std::max(all.y, 0.F);
                std::size_t last = 0;
                for (std::size_t i = 0; i < list->child_count(); ++i) {
                    const Node &row = *list->child(i);
                    const paint::Rect box = row.box();
                    last = std::stoul(std::string(row.get(Prop::id).text()));
                    EXPECT_TRUE(last != 0 || std::abs(box.y - all.y) < 1.5F);
                    if (box.y + box.height > 0 && box.y < 60) {
                        EXPECT_LE(box.y, bottom + 1e-3F);
                        bottom = box.y + box.height;
                    }
                }
                EXPECT_GE(bottom, std::min(all.y + all.height, 60.F) - 1.5F);
                EXPECT_TRUE(last != 99999 || std::abs(bottom - all.y - all.height) < 1.5F);
                window.check_picture();
            };
            check();
            for (const double to : {25.0, 40.0, 47.0, 100.0, 90.0, 500000.0, 499990.0}) {
                // The outer one has all of the height.
                outer->scroll_to(to);
                check();
            }
            outer->scroll_to(1e9);
            check();
            EXPECT_EQ(list->child(list->child_count() - 1)->get(Prop::id).text(), "99999");
            outer->scroll_to(0);
            check();
            EXPECT_EQ(list->child(0)->get(Prop::id).text(), "0");
            EXPECT_EQ(list->scroll_position(), 0);
            // The wheel over the list moves the area around it.
            window.move(50, 45);
            window.tree.pointer_scroll({.delta = {0, 50}, .notches = {}}, {}, window.now);
            check();
            EXPECT_EQ(outer->scroll_position(), 50);
        }
    }
}

TEST(List, MakesMoreRowsWhenMoreCanBeSeen) {
    Window window(100, 100);
    Node *around = window.add(Type::column);
    around->set(Prop::height, px(20));
    around->set(Prop::overflow, Value::choice(Overflow::hidden));
    Node *list = window.add(Type::list, around);
    list->set(Prop::count, px(1000));
    list->set(Prop::row_height, px(10));
    list->set(Prop::height, px(10000));
    list->set(Prop::shrink, px(0));
    list->set(Prop::on_row, Value::callback(1));
    window.settle();
    EXPECT_LE(list->child_count(), 3U);
    around->set(Prop::overflow, Value::choice(Overflow::visible));
    window.settle();
    EXPECT_GE(list->child_count(), 10U);
    EXPECT_LE(list->child_count(), 11U);
}

TEST(List, TakesTheHeightThatItsRowsTurnOutToHave) {
    Rows rows(6, true);
    rows.node->unset(Prop::height);
    rows.window.settle();
    float height = 0;
    for (std::size_t i = 0; i < 6; ++i) {
        height += Rows::height(i);
    }
    EXPECT_NEAR(rows.node->box().height, height, 1);
    EXPECT_EQ(rows.node->child_count(), 6U);
}

TEST(List, HasNeverMoreRowsThanTheLimit) {
    Window window(50, 5000);
    Node *list = window.add(Type::list);
    list->set(Prop::count, px(100000));
    list->set(Prop::row_height, px(1));
    list->set(Prop::on_row, Value::callback(1));
    window.settle();
    EXPECT_EQ(list->child_count(), limits::list_rows);
    window.check_picture();
}

TEST(List, RowsBelongToTheirList) {
    Rows rows(100);
    rows.node->child(2)->remove();
    rows.node->child(2)->move_to(0);
    rows.node->remove_children();
    EXPECT_FALSE(rows.node->child(2)->set(Prop::visible, Value::boolean(false)));
    rows.window.frame();
    EXPECT_EQ(rows.visible(), (std::vector<std::size_t>{0, 1, 2, 3, 4, 5}));
    rows.window.check_picture();
}

TEST(List, MillionsOfRowsStayExact) {
    Rows rows(10000000);
    for (const std::size_t row : {9999999UL, 5000001UL, 8388609UL}) {
        rows.node->scroll_to_row(row);
        rows.window.frame();
        const auto seen = rows.visible();
        EXPECT_EQ(seen.size(), 6U);
        EXPECT_NE(std::ranges::find(seen, row), seen.end());
        rows.node->scroll_to(rows.node->scroll_position() - 1);
        rows.window.frame();
        EXPECT_EQ(rows.visible().size(), 7U);
        rows.window.check_picture();
    }
}

TEST(List, RowsOfDifferentHeights) {
    Rows rows(5000, true, 1.5F);
    std::set<std::size_t> seen;
    // Slowly down: rows never jump.
    for (int i = 0; i < 300; ++i) {
        const auto before = rows.visible();
        std::map<std::size_t, float> places;
        for (std::size_t j = 0; j < rows.node->child_count(); ++j) {
            const Node *row = rows.node->child(j);
            places[std::stoul(std::string(row->get(Prop::id).text()))] = row->box().y;
        }
        rows.node->scroll_to(rows.node->scroll_position() + 4);
        rows.window.frame();
        for (std::size_t j = 0; j < rows.node->child_count(); ++j) {
            const Node *row = rows.node->child(j);
            const auto place = places.find(std::stoul(std::string(row->get(Prop::id).text())));
            if (place != places.end()) {
                ASSERT_NEAR(row->box().y, place->second - 4, 1.01) << "step " << i;
            }
        }
        for (const std::size_t row : rows.visible()) {
            seen.insert(row);
        }
    }
    EXPECT_EQ(seen.size(), *seen.rbegin() + 1);
    rows.window.check_picture();
    for (const std::size_t row : {4999UL, 0UL, 2500UL, 2501UL, 17UL}) {
        rows.node->scroll_to_row(row);
        rows.window.frame();
        const auto now = rows.visible();
        EXPECT_NE(std::ranges::find(now, row), now.end()) << row;
        rows.window.check_picture();
    }
    rows.node->scroll_to_row(4999);
    rows.window.frame();
    EXPECT_EQ(rows.visible().back(), 4999U);
}

TEST(List, FollowsItsCount) {
    Rows rows(3);
    EXPECT_EQ(rows.visible().size(), 3U);
    rows.node->set(Prop::count, px(100));
    rows.window.frame();
    EXPECT_EQ(rows.visible().size(), 6U);
    rows.node->scroll_to_row(99);
    rows.window.frame();
    rows.node->set(Prop::count, px(10));
    rows.window.frame();
    EXPECT_EQ(rows.visible(), (std::vector<std::size_t>{4, 5, 6, 7, 8, 9}));
    rows.window.check_picture();
    rows.node->set(Prop::count, px(0));
    rows.window.frame();
    EXPECT_EQ(rows.node->child_count(), 0U);
    rows.node->scroll_to_row(5);
    rows.window.frame();
    rows.window.check_picture();
}

TEST(List, RefreshFillsTheRowsAgain) {
    Rows rows(50);
    rows.window.rows_filled = 0;
    rows.node->refresh_rows();
    rows.window.frame();
    EXPECT_GE(rows.window.rows_filled, 6);
    EXPECT_EQ(rows.visible().size(), 6U);
    // Hidden lists keep no rows, but their place.
    rows.node->scroll_to(100);
    rows.window.frame();
    rows.window.hide();
    EXPECT_EQ(rows.node->child_count(), 0U);
    rows.window.frame_wanted = false;
    rows.window.tree.show();
    rows.window.frame();
    EXPECT_EQ(rows.visible().front(), 10U);
}

} // namespace
} // namespace minnow::ui
