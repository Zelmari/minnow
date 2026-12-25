#include "base/picture.hpp"

#include <gtest/gtest.h>

namespace minnow {
namespace {

TEST(PictureTest, IsFoundByNameWhileSomebodyKeepsIt) {
    auto one = Picture::create({.icon = "edit-copy", .file = {1, 2}});
    const auto two = Picture::create({});
    EXPECT_TRUE(one->name().starts_with("memory:"));
    EXPECT_NE(one->name(), two->name());
    EXPECT_EQ(Picture::find(one->name()), one);
    EXPECT_EQ(Picture::find(one->name())->content().icon, "edit-copy");
    EXPECT_EQ(Picture::find("memory:"), nullptr);
    const auto name = one->name();
    one.reset();
    EXPECT_EQ(Picture::find(name), nullptr);
    // A name never means another picture later.
    EXPECT_NE(Picture::create({})->name(), name);
}

} // namespace
} // namespace minnow
