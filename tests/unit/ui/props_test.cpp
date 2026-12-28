#include "ui/damage.hpp"
#include "ui/node.hpp"
#include "ui/props.hpp"
#include "ui/tree.hpp"

#include <gtest/gtest.h>

#include <array>
#include <set>
#include <string>
#include <vector>

namespace minnow::ui {
namespace {

using Kind = Value::Kind;

TEST(Props, EveryRowMakesSense) {
    std::set<std::string_view> names;
    for (std::size_t i = 0; i < prop_count; ++i) {
        const auto prop = static_cast<Prop>(i);
        const PropInfo &row = info(prop);
        SCOPED_TRACE(std::string_view(row.name));
        EXPECT_TRUE(names.insert(std::string_view(row.name)).second);
        ASSERT_NE(find_prop(row.name), nullptr);
        EXPECT_EQ(*find_prop(row.name), prop);
        EXPECT_NE(row.kinds, 0U);
        EXPECT_NE(row.types, 0U);
        const bool numeric =
            row.accepts(Kind::number) || row.accepts(Kind::percent) || row.accepts(Kind::numbers);
        EXPECT_EQ(numeric, row.low < row.high);
        EXPECT_EQ(row.accepts(Kind::choice), row.choices != Choices::none);
        for (std::size_t type = 0; type < type_count; ++type) {
            const Value &initial = initial_value(static_cast<Type>(type), prop);
            if (initial.kind() == Kind::none) {
                continue;
            }
            EXPECT_TRUE(row.accepts(initial.kind()));
            if (initial.kind() == Kind::number) {
                EXPECT_GE(initial.number(), row.low);
                EXPECT_LE(initial.number(), row.high);
            }
        }
    }
}

TEST(Props, NamesHaveNoTrailingUnderscore) {
    EXPECT_EQ(name(Type::switch_), "switch");
    ASSERT_NE(find_type("switch"), nullptr);
    EXPECT_EQ(*find_type("switch"), Type::switch_);
    EXPECT_EQ(find_type("switch_"), nullptr);
    EXPECT_EQ(choice_name(Choices::Cursor, 0), "default");
}

TEST(Props, WhatDecidesAboutAStateHasNoStates) {
    for (const Prop prop : {Prop::visible, Prop::enabled, Prop::focusable, Prop::on_click}) {
        EXPECT_FALSE(allowed_in(prop, State::hover)) << std::string_view(info(prop).name);
        EXPECT_TRUE(allowed_in(prop, State::normal)) << std::string_view(info(prop).name);
    }
    for (const Prop prop : {Prop::opacity, Prop::width, Prop::text, Prop::cursor}) {
        EXPECT_TRUE(allowed_in(prop, State::hover)) << std::string_view(info(prop).name);
    }
    for (const State state :
         {State::hover, State::focused, State::pressed, State::enter, State::leave}) {
        EXPECT_FALSE(allowed_in(Prop::visible, state));
    }
    EXPECT_TRUE(allowed_in(Prop::visible, State::disabled));
}

TEST(Props, FindsChoices) {
    EXPECT_EQ(find_choice(Choices::Align, "center"), static_cast<int>(Align::center));
    EXPECT_EQ(find_choice(Choices::Cursor, "row_resize"), static_cast<int>(Cursor::row_resize));
    EXPECT_EQ(find_choice(Choices::Justify, "space_between"),
              static_cast<int>(Justify::space_between));
    EXPECT_EQ(find_choice(Choices::Align, "middle"), -1);
    EXPECT_EQ(find_choice(Choices::Align, ""), -1);
    EXPECT_EQ(find_choice(Choices::none, "center"), -1);
    EXPECT_EQ(choice_name(Choices::Align, static_cast<unsigned>(Align::baseline)), "baseline");
    EXPECT_EQ(choice_name(Choices::Align, 5), "");
    EXPECT_EQ(choice_name(Choices::Align, 5000), "");
    EXPECT_EQ(find_prop("colour"), nullptr);
}

TEST(Value, KeepsWhatItWasGiven) {
    EXPECT_EQ(Value::number(2.5F).number(), 2.5F);
    EXPECT_EQ(Value::percent(50).number(), 50);
    EXPECT_TRUE(Value::boolean(true).boolean());
    EXPECT_EQ(Value::choice(Align::end).choice<Align>(), Align::end);
    EXPECT_EQ(Value::text("clock").text(), "clock");
    EXPECT_EQ(Value::text("").text(), "");
    EXPECT_EQ(Value::edges({1, 2, 3, 4}).edges(), (paint::Edges{1, 2, 3, 4}));
    EXPECT_EQ(Value::number(7).edges(), (paint::Edges{7, 7, 7, 7}));
    EXPECT_EQ(Value::number(7).corners(), (paint::Corners{7, 7, 7, 7}));
    EXPECT_FALSE(Value::callback(0));
    EXPECT_FALSE(Value());

    const std::array<paint::Stop, 2> stops{{{0, {1, 2, 3, 4}}, {1, {5, 6, 7, 8}}}};
    const Value gradient = Value::gradient(paint::Fill::Kind::linear, 90, stops);
    EXPECT_EQ(gradient.fill().kind, paint::Fill::Kind::linear);
    EXPECT_EQ(gradient.fill().angle, 90);
    ASSERT_EQ(gradient.fill().stops.size(), 2U);
    EXPECT_EQ(gradient.fill().stops[1].color, (paint::Color{5, 6, 7, 8}));
}

TEST(Value, WrongKindsAreEmpty) {
    const Value text = Value::text("12");
    EXPECT_EQ(text.number(), 0);
    EXPECT_FALSE(text.boolean());
    EXPECT_EQ(text.index(), 0U);
    EXPECT_TRUE(text.shadows().empty());
    EXPECT_EQ(text.fill().kind, paint::Fill::Kind::none);
    EXPECT_EQ(Value::number(3).text(), "");
}

TEST(Value, ComparesByContent) {
    EXPECT_EQ(Value::text("a"), Value::text("a"));
    EXPECT_NE(Value::text("a"), Value::text("b"));
    EXPECT_NE(Value::text("a"), Value::text("ab"));
    EXPECT_NE(Value::number(50), Value::percent(50));
    EXPECT_NE(Value::boolean(false), Value());
    EXPECT_EQ(Value::edges({1, 2, 3, 4}), Value::edges({1, 2, 3, 4}));
}

TEST(Value, SharesAndFreesItsBlock) {
    Value first = Value::text("shared");
    {
        const Value second = first;
        EXPECT_EQ(second.text().data(), first.text().data());
        first = Value::number(1);
        EXPECT_EQ(second.text(), "shared");
    }
    Value moved = Value::text("moved");
    first = std::move(moved);
    EXPECT_EQ(first.text(), "moved");
    const Value &same = first;
    first = same;
    EXPECT_EQ(first.text(), "moved");
}

TEST(Easing, MatchesCss) {
    EXPECT_NEAR(easing::linear.at(0.3F), 0.3F, 1e-3F);
    // Worked out from the Bézier formula with 200 steps in double precision.
    EXPECT_NEAR(easing::ease.at(0.5F), 0.8024F, 1e-3F);
    EXPECT_NEAR(easing::ease_in.at(0.5F), 0.3154F, 1e-3F);
    EXPECT_NEAR(easing::ease_out.at(0.5F), 0.6846F, 1e-3F);
    EXPECT_NEAR(easing::ease_in_out.at(0.5F), 0.5F, 1e-3F);
    EXPECT_NEAR((Easing{0.25F, 0, 0.75F, 1}).at(0.25F), 0.18235F, 1e-3F);
    for (const Easing &curve : {easing::ease, easing::ease_in, Easing{0, 5, 1, -3}}) {
        EXPECT_EQ(curve.at(-1), 0);
        EXPECT_EQ(curve.at(0), 0);
        EXPECT_EQ(curve.at(1), 1);
        EXPECT_EQ(curve.at(2), 1);
    }
    ASSERT_NE(easing::find("ease_out"), nullptr);
    EXPECT_EQ(easing::find("bounce"), nullptr);
}

TEST(Damage, MergesWhatCostsNothing) {
    Damage damage;
    damage.add({0, 0, 0, 10});
    damage.add({5, 5, -1, 4});
    EXPECT_TRUE(damage.empty());
    damage.add({0, 0, 10, 10});
    damage.add({2, 2, 3, 3});
    ASSERT_EQ(damage.areas().size(), 1U);
    damage.add({10, 0, 10, 10});
    ASSERT_EQ(damage.areas().size(), 1U);
    EXPECT_EQ(damage.areas()[0], (paint::Area{0, 0, 20, 10}));
    damage.add({100, 100, 5, 5});
    EXPECT_EQ(damage.areas().size(), 2U);
}

TEST(Damage, StaysSmallAndCoversEverything) {
    Damage damage;
    std::vector<paint::Area> added;
    unsigned seed = 7;
    const auto random = [&](int limit) {
        seed = seed * 1103515245U + 12345U;
        return static_cast<int>((seed >> 16U) % static_cast<unsigned>(limit));
    };
    for (int i = 0; i < 300; ++i) {
        added.push_back({random(500), random(500), 1 + random(30), 1 + random(30)});
        damage.add(added.back());
        ASSERT_LE(damage.areas().size(), Damage::limit);
        for (const paint::Area &area : added) {
            // Every corner pixel has to be inside of some area.
            for (const auto &[x, y] : {std::pair{area.x, area.y},
                                       {area.x + area.width - 1, area.y},
                                       {area.x, area.y + area.height - 1},
                                       {area.x + area.width - 1, area.y + area.height - 1}}) {
                bool covered = false;
                for (const paint::Area &part : damage.areas()) {
                    covered |= !empty(intersection(part, {x, y, 1, 1}));
                }
                ASSERT_TRUE(covered);
            }
        }
    }
}

} // namespace
} // namespace minnow::ui
