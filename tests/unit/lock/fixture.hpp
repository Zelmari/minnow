#pragma once

#include "base/loop.hpp"

#include <chrono>
#include <cstdlib>
#include <functional>
#include <gtest/gtest.h>
#include <stdexcept>
#include <string>

namespace minnow::lock {

using namespace std::chrono_literals;

class LoopTest : public testing::Test {
  protected:
    // What minnow-auth does from now on, see fake_auth.cpp.
    static void play(const std::string &steps) { setenv("MINNOW_FAKE_AUTH", steps.c_str(), 1); }

    void until(const std::function<bool()> &condition) {
        const auto deadline = Loop::Clock::now() + 20s;
        while (!condition()) {
            if (Loop::Clock::now() > deadline) {
                throw std::runtime_error("nothing happened");
            }
            loop->turn(50ms);
        }
    }

    std::unique_ptr<Loop> loop = std::move(*Loop::create());
};

} // namespace minnow::lock
