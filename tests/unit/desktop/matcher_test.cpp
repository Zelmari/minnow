#include "desktop/matcher.hpp"

#include <algorithm>
#include <gtest/gtest.h>
#include <iterator>
#include <map>
#include <random>
#include <string>
#include <vector>

namespace minnow::desktop {
namespace {

constexpr auto windows = Matcher::Side::windows;
constexpr auto identifiers = Matcher::Side::identifiers;
using Matches = std::vector<std::pair<Matcher::Key, Matcher::Key>>;

class MatcherTest : public testing::Test {
  protected:
    void add(Matcher::Side side, Matcher::Key key, const char *title, const char *app_id = "app") {
        matcher.add(side, key);
        matcher.set_title(side, key, title);
        matcher.set_app_id(side, key, app_id);
    }
    Matches look() {
        auto result = matcher.look();
        std::ranges::sort(result);
        return result;
    }
    Matcher matcher;
};

TEST_F(MatcherTest, MatchesByTitleAndApp) {
    add(windows, 1, "a", "x");
    add(windows, 2, "b", "x");
    add(windows, 3, "a", "y");
    add(identifiers, 10, "a", "y");
    add(identifiers, 11, "b", "x");
    add(identifiers, 12, "a", "x");
    EXPECT_TRUE(matcher.wants_look());
    EXPECT_EQ(look(), (Matches{{1, 12}, {2, 11}, {3, 10}}));
    EXPECT_FALSE(matcher.wants_look());
}

TEST_F(MatcherTest, NeverGuessesBetweenEqualWindows) {
    add(windows, 1, "foot");
    add(windows, 2, "foot");
    add(identifiers, 10, "foot");
    add(identifiers, 11, "foot");
    EXPECT_EQ(look(), Matches{});
    EXPECT_FALSE(matcher.wants_look());

    // One title change tells both apart, even if it does not last.
    matcher.set_title(windows, 2, "vim");
    matcher.set_title(identifiers, 10, "vim");
    EXPECT_TRUE(matcher.wants_look());
    EXPECT_EQ(look(), (Matches{{1, 11}, {2, 10}}));
}

TEST_F(MatcherTest, TheLastOneOfEqualWindowsMatches) {
    add(windows, 1, "foot");
    add(windows, 2, "foot");
    add(identifiers, 10, "foot");
    add(identifiers, 11, "foot");
    look();
    matcher.remove(windows, 1);
    matcher.remove(identifiers, 11);
    EXPECT_EQ(look(), (Matches{{2, 10}}));
}

TEST_F(MatcherTest, NewWindowIsNotAnOldOne) {
    add(windows, 1, "foot");
    add(windows, 2, "foot");
    add(identifiers, 10, "foot");
    add(identifiers, 11, "foot");
    look();
    add(windows, 3, "foot");
    add(identifiers, 12, "foot");
    EXPECT_EQ(look(), (Matches{{3, 12}}));
}

TEST_F(MatcherTest, WaitsUntilBothListsAreComplete) {
    add(windows, 1, "foot");
    EXPECT_FALSE(matcher.wants_look());
    EXPECT_EQ(look(), Matches{});
    add(identifiers, 10, "foot");
    add(identifiers, 11, "foot");
    // One list is behind, so the only window on this side could be either.
    EXPECT_EQ(look(), Matches{});
    add(windows, 2, "foot");
    EXPECT_EQ(look(), Matches{});
    matcher.set_title(windows, 1, "a");
    matcher.set_title(identifiers, 11, "a");
    EXPECT_EQ(look(), (Matches{{1, 11}, {2, 10}}));
}

TEST_F(MatcherTest, IgnoresATextTheListsDisagreeAbout) {
    add(windows, 1, "a", "steam");
    add(windows, 2, "b", "steam");
    add(windows, 3, "same", "gimp");
    add(windows, 4, "same", "foot");
    add(identifiers, 10, "a", "");
    add(identifiers, 11, "b", "");
    add(identifiers, 12, "same", "foot");
    add(identifiers, 13, "same", "");
    EXPECT_EQ(look(), (Matches{{1, 10}, {2, 11}}));
}

TEST_F(MatcherTest, UnknownKeysDoNothing) {
    matcher.set_title(windows, 5, "x");
    matcher.set_app_id(identifiers, 5, "x");
    matcher.remove(windows, 5);
    EXPECT_FALSE(matcher.wants_look());
    EXPECT_EQ(look(), Matches{});
}

// Windows open, close and change titles at random, and few titles are unique.
// Every match has to be right.
TEST_F(MatcherTest, RandomHistoriesAreNeverMatchedWrongly) {
    for (unsigned seed = 1; seed <= 300; ++seed) {
        std::mt19937 random(seed);
        const auto pick = [&](std::size_t count) { return random() % count; };
        Matcher tested;
        // From the key in the first list to the key in the second.
        std::map<Matcher::Key, Matcher::Key> open;
        Matcher::Key next = 1;
        std::size_t matched = 0;
        for (int step = 0; step < 400; ++step) {
            const auto action = pick(10);
            if (open.size() < 3 || (action < 3 && open.size() < 12)) {
                const auto window = next++;
                const auto identifier = 1000000 + window;
                open.emplace(window, identifier);
                const auto title = std::to_string(pick(3));
                tested.add(windows, window);
                tested.set_title(windows, window, title);
                tested.add(identifiers, identifier);
                tested.set_title(identifiers, identifier, title);
            } else {
                auto place =
                    std::next(open.begin(), static_cast<std::ptrdiff_t>(pick(open.size())));
                const auto [window, identifier] = *place;
                if (action < 6) {
                    tested.remove(identifiers, identifier);
                    tested.remove(windows, window);
                    open.erase(place);
                } else {
                    const auto title = std::to_string(pick(3));
                    tested.set_title(identifiers, identifier, title);
                    tested.set_title(windows, window, title);
                }
            }
            if (pick(3) == 0) {
                for (const auto &[window, identifier] : tested.look()) {
                    ASSERT_TRUE(open.contains(window)) << "seed " << seed;
                    ASSERT_EQ(open.at(window), identifier) << "seed " << seed;
                    ++matched;
                }
            }
        }
        EXPECT_GT(matched, 50U);
    }
}

} // namespace
} // namespace minnow::desktop
