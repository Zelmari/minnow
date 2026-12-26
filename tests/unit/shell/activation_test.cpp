#include "fixture.hpp"

namespace minnow::shell {
namespace {

using Requests = std::vector<std::string>;

class ActivationTest : public ShellTest {
  protected:
    void SetUp() override {
        start(R"(
            local ui = require("minnow.ui")
            ui.bar { id = "main", height = 30, content = function() return ui.row {} end }
        )");
        view = &shell->config()->windows().shown().front().view;
        tokens = &view->screen().activation();
    }
    void act(Loop::Clock::time_point now) {
        tokens->acted(view->window(), {.seat = 0, .serial = 0}, now);
        settle();
    }

    const View *view = nullptr;
    ActivationTokens *tokens = nullptr;
    const Loop::Clock::time_point begin = Loop::Clock::now();
};

TEST_F(ActivationTest, NothingIsAskedUntilSomebodyNeedsIt) {
    click(window("minnow-main"), 5, 5);
    EXPECT_EQ(compositor->token_requests, Requests());
    tokens->enable();
    EXPECT_EQ(compositor->token_requests, Requests());
}

TEST_F(ActivationTest, AClickPreparesOne) {
    tokens->enable();
    // Again if the computer was so busy that the click is no longer recent.
    until([this] {
        click(window("minnow-main"), 5, 5);
        return tokens->take() == compositor->token;
    });
    const auto &request = compositor->token_requests.front();
    EXPECT_TRUE(request.starts_with("serial ") && request.ends_with(" surface ")) << request;
    EXPECT_EQ(tokens->take(), "") << "each is for one program";
}

TEST_F(ActivationTest, OnlyJustAfterTheUserHasDoneSomething) {
    tokens->enable();
    EXPECT_EQ(tokens->take(begin), "");
    act(begin);
    EXPECT_EQ(tokens->take(begin + 2s), "");
    // A key that starts something at once uses the token of the one before.
    compositor->token = "newer";
    const auto later = begin + 20s;
    tokens->acted(view->window(), {}, later);
    EXPECT_EQ(tokens->take(later), "token-1");
    settle();
    EXPECT_EQ(tokens->take(later), "newer");
}

TEST_F(ActivationTest, OldTokensAreNotUsed) {
    tokens->enable();
    act(begin);
    compositor->token = "newer";
    const auto later = begin + 40s;
    tokens->acted(view->window(), {}, later);
    EXPECT_EQ(tokens->take(later), "");
    settle();
    EXPECT_EQ(tokens->take(later), "newer");
}

TEST_F(ActivationTest, TypingDoesNotAskForEachKey) {
    tokens->enable();
    for (int i = 0; i < 30; ++i) {
        act(begin + i * 100ms);
    }
    EXPECT_EQ(compositor->token_requests.size(), 3U);
}

} // namespace
} // namespace minnow::shell
