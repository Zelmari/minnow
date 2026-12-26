#include "wayland/geometry.hpp"

#include <climits>
#include <gtest/gtest.h>
#include <random>
#include <vector>

namespace minnow::wayland {
namespace {

TEST(Damage, KeepsSeparateAreasAndJoinsOverlappingOnes) {
    Damage damage;
    EXPECT_TRUE(damage.empty());
    damage.add({0, 0, 10, 10});
    damage.add({20, 0, 10, 10});
    // Neighbours that only touch stay apart.
    damage.add({10, 0, 5, 10});
    EXPECT_EQ(damage.areas().size(), 3U);
    // This reaches two of them, and their union reaches the third.
    damage.add({8, 5, 15, 2});
    ASSERT_EQ(damage.areas().size(), 1U);
    EXPECT_EQ(damage.areas()[0], (Area{0, 0, 30, 10}));
    EXPECT_TRUE(damage.contains({5, 5, 10, 5}));
    EXPECT_FALSE(damage.contains({5, 5, 10, 6}));
}

TEST(Damage, IgnoresEmptyAreasAndSurvivesHugeOnes) {
    Damage damage;
    damage.add({0, 0, 0, 10});
    damage.add({0, 0, 10, -1});
    damage.add({INT_MAX, INT_MAX, INT_MAX, INT_MAX});
    damage.clip({100, 100});
    EXPECT_TRUE(damage.empty());
    damage.add({INT_MIN, INT_MIN, INT_MAX, INT_MAX});
    damage.add({-5, -5, INT_MAX, INT_MAX});
    damage.clip({100, 50});
    ASSERT_EQ(damage.areas().size(), 1U);
    EXPECT_EQ(damage.areas()[0], (Area{0, 0, 100, 50}));
    damage.clip({0, 0});
    EXPECT_TRUE(damage.empty());
}

TEST(Damage, CoversEverythingThatWasAdded) {
    std::mt19937 random(1);
    const auto number = [&](int from, int to) {
        return std::uniform_int_distribution(from, to)(random);
    };
    constexpr int side = 64;
    for (int round = 0; round < 2000; ++round) {
        std::vector<bool> wanted(side * side);
        Damage damage;
        const int count = number(1, 30);
        for (int i = 0; i < count; ++i) {
            const Area area{number(-10, side), number(-10, side), number(0, 20), number(0, 20)};
            damage.add(area);
            for (int y = std::max(area.y, 0); y < std::min(area.y + area.height, side); ++y) {
                for (int x = std::max(area.x, 0); x < std::min(area.x + area.width, side); ++x) {
                    wanted[static_cast<std::size_t>(y * side + x)] = true;
                }
            }
        }
        damage.clip({side, side});
        ASSERT_LE(damage.areas().size(), Damage::most);
        std::vector<int> covered(side * side);
        for (const auto &area : damage.areas()) {
            ASSERT_FALSE(area.empty());
            for (int y = area.y; y < area.y + area.height; ++y) {
                for (int x = area.x; x < area.x + area.width; ++x) {
                    ++covered.at(static_cast<std::size_t>(y * side + x));
                }
            }
        }
        for (std::size_t i = 0; i < wanted.size(); ++i) {
            ASSERT_LE(covered[i], 1) << "areas overlap";
            ASSERT_TRUE(!wanted[i] || covered[i] == 1) << "a pixel is missing";
        }
    }
}

} // namespace
} // namespace minnow::wayland
