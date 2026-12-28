#include "base/short_text.hpp"

#include <array>
#include <gtest/gtest.h>

namespace minnow {
namespace {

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
