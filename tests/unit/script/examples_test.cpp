#include "examples.hpp"

#include "base/loop.hpp"

#include <gtest/gtest.h>

namespace minnow::script {
namespace {

// Everything in the docs works as it is written there.
TEST(Examples, Work) {
    const auto loop = Loop::create().value();
    ASSERT_GT(examples().size(), 50U);
    for (const auto &example : examples()) {
        const auto result = check_text(*loop, example.code, example.files);
        EXPECT_EQ(result.problems.empty(), !example.wrong) << example.place << "\n"
                                                           << result.text() << example.code;
    }
}

} // namespace
} // namespace minnow::script
