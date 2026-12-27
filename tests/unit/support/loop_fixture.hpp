#pragma once

#include "base/loop.hpp"

#include <array>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <functional>
#include <gtest/gtest.h>
#include <iterator>
#include <string>
#include <string_view>
#include <system_error>
#include <thread>

namespace minnow::testing {

using namespace std::chrono_literals;

// A loop, and a folder that is deleted afterwards.
class LoopFixture : public ::testing::Test {
  protected:
    LoopFixture() {
        std::string name = std::filesystem::temp_directory_path() / "minnow-test-XXXXXX";
        folder = mkdtemp(name.data());
    }
    // A program that a test has started may still be writing there. Try again then.
    ~LoopFixture() override {
        std::error_code problem;
        for (int attempt = 0; attempt < 50; ++attempt) {
            std::filesystem::remove_all(folder, problem);
            if (!problem) {
                return;
            }
            std::this_thread::sleep_for(20ms);
        }
        ADD_FAILURE() << "cannot delete " << folder << ": " << problem.message();
    }

    // Runs the loop until the condition holds. The limit only matters if it never does.
    [[nodiscard]] bool until(const std::function<bool()> &condition) {
        const auto deadline = Loop::Clock::now() + 20s;
        while (!condition()) {
            if (Loop::Clock::now() > deadline) {
                return false;
            }
            loop->turn(20ms);
        }
        return true;
    }

    void run_for(Loop::Duration time) {
        const auto end = Loop::Clock::now() + time;
        while (Loop::Clock::now() < end) {
            loop->turn(end - Loop::Clock::now());
        }
    }

    std::string path(std::string_view name) const { return folder + '/' + std::string(name); }

    // Writes a file, and the folders it is in.
    std::string put(std::string_view name, std::string_view text) const {
        const auto file = path(name);
        std::filesystem::create_directories(std::filesystem::path(file).parent_path());
        std::ofstream(file, std::ios::binary | std::ios::trunc) << text;
        return file;
    }

    static std::string text_of(const std::string &file) {
        std::ifstream stream(file, std::ios::binary);
        return {std::istreambuf_iterator<char>(stream), {}};
    }

    std::string folder;
    std::unique_ptr<Loop> loop = std::move(*Loop::create());
};

} // namespace minnow::testing
