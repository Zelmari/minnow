#pragma once

#include "base/loop.hpp"
#include "script/binding.hpp"
#include "script/engine.hpp"

#include <functional>
#include <gtest/gtest.h>
#include <lua.hpp>
#include <memory>
#include <string>
#include <vector>

namespace minnow::script {

// The module in tests/unit/script/api.
std::span<const Type *const> test_modules() noexcept;

// Runs configs from a string. What they print and do wrong is collected.
class ScriptTest : public testing::Test {
  protected:
    void SetUp() override {
        loop = Loop::create().value();
        reactor = std::make_unique<Reactor>(*loop);
        modules = std::make_unique<Modules>(*loop, test_modules());
        restart();
    }
    void TearDown() override {
        engine.reset();
        modules.reset();
        Reactor::stop_unused_services();
        EXPECT_EQ(Reactor::edges(), 0U);
    }

    // Starts again with an empty Lua state.
    void restart(Engine::Options options = {}) {
        engine.reset();
        printed.clear();
        problems.clear();
        options.modules = modules.get();
        options.problem = [this](const Problem &problem) { problems.push_back(problem); };
        options.log = [this](Engine::Level, std::string_view text) {
            printed += std::string(text) + "\n";
        };
        engine = Engine::create(std::move(options)).value();
    }

    bool run(std::string_view text, const std::string &name = "config.lua") {
        const bool worked = engine->run_text(text, name);
        Reactor::run_effects();
        return worked;
    }
    // Runs a text that must fail and returns its only problem.
    Problem problem(std::string_view text) {
        problems.clear();
        run(text);
        EXPECT_EQ(problems.size(), 1U) << text;
        return problems.empty() ? Problem{} : problems.front();
    }
    std::string message(std::string_view text) { return problem(text).message; }
    // Does the same work with a new engine each time. In the first round the
    // first request of the config for more memory fails, then the second, and
    // so on, until a round gets all it wants. Returns the number of rounds.
    int refuse_each_allocation(const std::function<void()> &start,
                               const std::function<void()> &work) {
        struct Memory {
            static void *allocate(void *self, void *block, std::size_t old_size,
                                  std::size_t new_size) {
                auto &memory = *static_cast<Memory *>(self);
                lua_Debug info;
                if (memory.left > 0 && new_size > (block ? old_size : 0) &&
                    lua_getstack(memory.state, 0, &info) != 0 && --memory.left < 2) {
                    return nullptr; // twice, because Lua tries again
                }
                return memory.original(memory.engine, block, old_size, new_size);
            }
            lua_State *state;
            int left;
            void *engine = nullptr;
            lua_Alloc original = lua_getallocf(state, &engine);
        };
        for (int round = 1;; ++round) {
            start();
            Memory memory{.state = engine->state(), .left = round + 1};
            lua_setallocf(memory.state, Memory::allocate, &memory);
            work();
            EXPECT_FALSE(Reactor::current());
            const bool refused = memory.left < 2;
            memory.left = 0;
            lua_gc(memory.state, LUA_GCCOLLECT);
            // Nothing that is still there may refer to something that is gone.
            Reactor::run_effects();
            EXPECT_TRUE(engine->run_text("return 1", "later.lua")) << all_problems();
            lua_setallocf(memory.state, memory.original, memory.engine);
            engine.reset();
            if (!refused) {
                EXPECT_EQ(all_problems(), "");
                return round;
            }
            if (testing::Test::HasFailure()) {
                ADD_FAILURE() << "in round " << round << "\n" << all_problems();
                return round;
            }
        }
    }
    // "3:14 message", one line for each.
    std::string problem_lines() const {
        std::string all;
        for (const auto &entry : problems) {
            all += std::to_string(entry.line) + ":" + std::to_string(entry.column) + " " +
                   entry.message + "\n";
        }
        return all;
    }
    // All problems as text, for tests that expect none.
    std::string all_problems() const {
        std::string text;
        for (const auto &entry : problems) {
            text += entry.text() + "\n";
        }
        return text;
    }
    // Runs the loop until a condition is true.
    template <typename Condition> void wait_for(Condition condition) {
        const auto limit = Loop::Clock::now() + std::chrono::seconds(20);
        while (!condition() && Loop::Clock::now() < limit) {
            loop->turn(std::chrono::seconds(1));
        }
        EXPECT_TRUE(condition());
    }

    std::unique_ptr<Loop> loop;
    std::unique_ptr<Reactor> reactor;
    std::unique_ptr<Modules> modules;
    std::unique_ptr<Engine> engine;
    std::string printed;
    std::vector<Problem> problems;
};

} // namespace minnow::script
