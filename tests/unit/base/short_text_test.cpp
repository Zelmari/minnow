#include "base/short_text.hpp"

#include <array>
#include <gtest/gtest.h>
#include <type_traits>

namespace minnow {
namespace {

// One byte holds the length.
template <std::size_t limit>
concept possible = requires { typename ShortText<limit>; };
static_assert(possible<255> && !possible<256>);

// Longer texts are never cut off.
static_assert(std::is_convertible_v<const char (&)[6], ShortText<5>>);
static_assert(!std::is_convertible_v<const char (&)[7], ShortText<5>>);

TEST(ShortText, IsTheTextItWasMadeFrom) {
    static constexpr std::array<ShortText<5>, 4> texts{"", "a", "12345", ShortText<5>()};
    EXPECT_EQ(texts[0], "");
    EXPECT_EQ(texts[1], "a");
    EXPECT_EQ(texts[2], "12345");
    EXPECT_EQ(texts[3], "");
    static_assert(sizeof(texts) == 24);
}

} // namespace
} // namespace minnow
