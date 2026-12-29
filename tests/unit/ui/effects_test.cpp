#include "support.hpp"

#include "ui/defaults.hpp"

#include <gtest/gtest.h>

#include <algorithm>
#include <map>
#include <memory>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

// Shaders, blur and live pictures, drawn by something that only pretends.
namespace minnow::ui {
namespace {

using namespace test;

constexpr paint::Color red{255, 0, 0, 255}, green{0, 255, 0, 255}, blue{0, 0, 255, 255};

class FakeEffects final : public Effects {
  public:
    // The code says what it does: "still", "moving" or "broken".
    Drawn shader(Node &node, const paint::Rect &rect, const paint::Corners &corners,
                 const Shader &shader) override {
        times.push_back(shader.time);
        inputs.assign(shader.inputs.begin(), shader.inputs.end());
        drawn[&node]++;
        if (shader.code == "broken") {
            return Drawn::broken;
        }
        // Another color each time.
        const bool moves = shader.code == "moving";
        const auto level = static_cast<std::uint8_t>(moves ? std::fmod(shader.time * 100, 256) : 9);
        canvas->box(
            rect, corners,
            {.kind = paint::Fill::Kind::solid,
             .color = {level, 200, 0, static_cast<std::uint8_t>(std::lround(255 * shader.opacity))},
             .angle = 0,
             .stops = {}});
        return moves ? Drawn::moving : Drawn::still;
    }
    // The mean of everything within reach, which shows when a part is missing.
    void blur(const paint::Rect &rect, const paint::Corners & /*corners*/,
              float deviation) override {
        deviations.push_back(deviation);
        const int reach = paint::blur_reach(deviation);
        const auto before = canvas->pixels;
        const auto pixel = [&](int x, int y) {
            x = std::clamp(x, 0, canvas->width - 1);
            y = std::clamp(y, 0, canvas->height - 1);
            return before[static_cast<std::size_t>(y * canvas->width + x)];
        };
        const int left = static_cast<int>(rect.x), top = static_cast<int>(rect.y);
        for (int y = std::max(top, 0); y < std::min(top + int(rect.height), canvas->height); ++y) {
            for (int x = std::max(left, 0); x < std::min(left + int(rect.width), canvas->width);
                 ++x) {
                FakeCanvas::Pixel mean{};
                for (const auto &[dx, dy] :
                     {std::pair{-reach, 0}, {reach, 0}, {0, -reach}, {0, reach}, {0, 0}}) {
                    const auto &one = pixel(x + dx, y + dy);
                    for (std::size_t i = 0; i < 4; ++i) {
                        mean[i] += one[i] / 5;
                    }
                }
                if (inside(x, y)) {
                    canvas->pixels[static_cast<std::size_t>(y * canvas->width + x)] = mean;
                }
            }
        }
    }
    Live live(Node &node, std::string_view window) override {
        names.emplace_back(window);
        drawn[&node]++;
        const auto found = windows.find(std::string(window));
        if (found == windows.end()) {
            return {.over = true};
        }
        return found->second;
    }
    void live(const Live & /*live*/, const paint::Rect &rect, const paint::Corners &corners,
              float opacity) override {
        shown.push_back(rect);
        canvas->box(rect, corners,
                    {.kind = paint::Fill::Kind::solid,
                     .color = {0, 0, 255, static_cast<std::uint8_t>(std::lround(255 * opacity))},
                     .angle = 0,
                     .stops = {}});
    }
    bool inside(int x, int y) const {
        return std::ranges::any_of(areas, [&](const paint::Area &area) {
            return x >= area.x && y >= area.y && x < area.x + area.width &&
                   y < area.y + area.height;
        });
    }

    FakeCanvas *canvas = nullptr;
    std::vector<paint::Area> areas; // that are drawn in this frame
    std::vector<float> times, deviations;
    std::vector<ShaderInput> inputs;
    std::map<const Node *, int> drawn;
    std::vector<std::string> names;
    std::map<std::string, Live> windows;
    std::vector<paint::Rect> shown;
};

struct WithEffects : testing::Test {
    // Returns whether something was drawn.
    bool frame(Clock::duration later = 0ms) {
        window.now += later;
        window.frame_wanted = false;
        const auto &damage = window.tree.update(window.now);
        const std::vector<paint::Area> areas(damage.areas().begin(), damage.areas().end());
        draw(window.canvas, areas);
        return !areas.empty();
    }
    void draw(FakeCanvas &canvas, std::vector<paint::Area> areas) {
        effects.canvas = &canvas;
        effects.areas = std::move(areas);
        window.tree.paint(canvas, effects.areas, &effects);
    }
    // The damage was enough if drawing everything again gives the same picture.
    void check_picture() {
        FakeCanvas fresh(window.canvas.width, window.canvas.height);
        draw(fresh, {{0, 0, fresh.width, fresh.height}});
        int wrong = 0;
        for (std::size_t i = 0; i < fresh.pixels.size(); ++i) {
            for (std::size_t channel = 0; channel < 4; ++channel) {
                wrong +=
                    std::abs(fresh.pixels[i][channel] - window.canvas.pixels[i][channel]) > 1e-3F
                        ? 1
                        : 0;
            }
        }
        EXPECT_EQ(wrong, 0) << "wrong channels";
    }
    Node *shader(std::string_view code, Node *parent = nullptr) {
        Node *node = window.add(Type::shader, parent);
        node->set(Prop::code, Value::text(code));
        node->set(Prop::width, px(40));
        node->set(Prop::height, px(20));
        return node;
    }
    Node *box(float width, float height, paint::Color color, Node *parent = nullptr) {
        Node *node = window.add(Type::box, parent);
        node->set(Prop::width, px(width));
        node->set(Prop::height, px(height));
        node->set(Prop::background, Value::color(color));
        return node;
    }

    FakeEffects effects;
    Window window{200, 100};
};

TEST_F(WithEffects, AStillShaderCausesNoFrames) {
    Node *node = shader("still");
    ASSERT_TRUE(frame());
    EXPECT_TRUE(window.tree.needs_gpu());
    EXPECT_FALSE(window.frame_wanted);
    EXPECT_FALSE(window.timer);
    EXPECT_FALSE(frame(1s));
    EXPECT_EQ(effects.drawn[node], 1);
}

TEST_F(WithEffects, AMovingShaderIsDrawnInEveryFrame) {
    Node *around = window.add(Type::box);
    Node *node = shader("moving", around);
    for (int i = 0; i < 5; ++i) {
        frame(100ms);
        EXPECT_TRUE(window.frame_wanted) << i;
        check_picture();
    }
    EXPECT_FALSE(window.timer);
    // Drawing a part of it again must not mix two times.
    EXPECT_FLOAT_EQ(effects.times.back(), 0.4F);
    // Nobody sees it, so it stops, and goes on after that.
    for (const auto &[prop, hidden, seen] :
         {std::tuple{Prop::opacity, px(0), px(1)},
          {Prop::visible, Value::boolean(false), Value::boolean(true)}}) {
        around->set(prop, hidden);
        frame(100ms);
        frame(100ms);
        EXPECT_FALSE(window.frame_wanted);
        EXPECT_FALSE(frame(100ms));
        around->set(prop, seen);
        frame(100ms);
        frame(100ms);
        EXPECT_TRUE(window.frame_wanted);
        check_picture();
    }
    window.context.set_reduced_motion(true);
    frame(100ms);
    EXPECT_FALSE(window.frame_wanted);
    check_picture();
    window.context.set_reduced_motion(false);
    EXPECT_TRUE(window.frame_wanted);
    frame(100ms);
    EXPECT_TRUE(window.frame_wanted);
    node->set(Prop::code, Value::text("still"));
    frame(100ms);
    frame(100ms);
    EXPECT_FALSE(frame(100ms));
    EXPECT_FALSE(window.frame_wanted);
}

TEST_F(WithEffects, AShaderCanHaveItsOwnFrameRate) {
    Node *node = shader("moving");
    node->set(Prop::frame_rate, px(10));
    Node *other = box(5, 5, red);
    frame();
    frame();
    const int before = effects.drawn[node];
    for (int i = 1; i <= 5; ++i) {
        EXPECT_FALSE(window.frame_wanted);
        ASSERT_TRUE(window.timer);
        const auto pause = *window.timer - window.now;
        EXPECT_NEAR(std::chrono::duration<double>(pause).count(), 0.1, 0.001);
        window.now += pause;
        window.wake();
        EXPECT_TRUE(window.frame_wanted);
        EXPECT_TRUE(frame());
        EXPECT_EQ(effects.drawn[node], before + i);
    }
    // Another change comes in between. The timer stays, and so does the picture of the shader.
    const auto time = effects.times.back();
    other->set(Prop::background, Value::color(green));
    node->set(Prop::opacity, px(0.5F));
    frame(50ms);
    EXPECT_EQ(effects.times.back(), time);
    ASSERT_TRUE(window.timer);
    EXPECT_NEAR(std::chrono::duration<double>(*window.timer - window.now).count(), 0.05, 0.001);
    window.hide();
    EXPECT_FALSE(window.timer);
}

TEST_F(WithEffects, AShaderThatIsScrolledAwayRests) {
    Node *scroll = window.add(Type::scroll);
    scroll->set(Prop::height, px(50));
    Node *node = shader("moving", scroll);
    box(40, 500, red, scroll);
    frame();
    frame(16ms);
    EXPECT_TRUE(window.frame_wanted);
    const auto scroll_to = [&](double place) {
        scroll->scroll_to(place);
        frame(16ms);
        frame(16ms);
    };
    scroll_to(300);
    EXPECT_LT(node->box().y, -20);
    EXPECT_FALSE(window.frame_wanted);
    const int before = effects.drawn[node];
    EXPECT_FALSE(frame(16ms));
    EXPECT_EQ(effects.drawn[node], before);
    scroll_to(0);
    EXPECT_TRUE(window.frame_wanted);
    EXPECT_GT(effects.drawn[node], before);
    check_picture();
}

TEST_F(WithEffects, ABrokenShaderShowsTheFallback) {
    Node *node = shader("broken");
    node->set(Prop::background, Value::color(red), State::fallback);
    Node *other = shader("still");
    frame();
    ASSERT_TRUE(window.frame_wanted);
    frame();
    EXPECT_TRUE(node->has_state(State::fallback));
    EXPECT_FALSE(other->has_state(State::fallback));
    EXPECT_EQ(window.canvas.at(5, 5), red);
    EXPECT_FALSE(frame(1s));
    EXPECT_EQ(effects.drawn[node], 1);
    node->set(Prop::code, Value::text("still"));
    frame();
    EXPECT_FALSE(node->has_state(State::fallback));
    EXPECT_EQ(window.canvas.at(5, 5), (paint::Color{9, 200, 0, 255}));
    check_picture();
}

TEST_F(WithEffects, InputsHaveTransitions) {
    const auto inputs = [](float strength, paint::Color color) {
        const std::vector<ShaderInput> list{{.name = {"strength"}, .number = strength},
                                            {.name = {"tint"}, .color = color, .is_color = 1}};
        return Value::inputs(list);
    };
    Node *node = shader("still");
    node->set(Prop::inputs, inputs(0, red));
    node->set(Prop::transition, Value::transitions(std::array{Transition{
                                    .duration = 1, .delay = 0, .easing = easing::linear}}));
    frame();
    node->set(Prop::inputs, inputs(10, blue));
    frame();
    frame(500ms);
    ASSERT_EQ(effects.inputs.size(), 2U);
    EXPECT_NEAR(effects.inputs[0].number, 5, 0.01);
    EXPECT_NEAR(effects.inputs[1].color.blue, 128, 1);
    frame(501ms);
    EXPECT_EQ(effects.inputs[0].number, 10);
    frame();
    EXPECT_FALSE(window.frame_wanted);
}

// Whatever changes behind it, blur is never drawn with a part of the old picture.
TEST_F(WithEffects, BlurIsDrawnAgainWithEverythingAroundIt) {
    Node *stack = window.add(Type::box);
    stack->set(Prop::width, px(200));
    stack->set(Prop::height, px(100));
    Node *grid = window.add(Type::column, stack);
    std::vector<Node *> boxes;
    for (int y = 0; y < 10; ++y) {
        Node *row = window.add(Type::row, grid);
        for (int x = 0; x < 20; ++x) {
            boxes.push_back(box(10, 10, (x + y) % 2 == 0 ? red : blue, row));
        }
    }
    Node *glass = window.add(Type::box, stack);
    glass->set(Prop::position, Value::choice(Position::absolute));
    glass->set(Prop::left, px(30));
    glass->set(Prop::top, px(20));
    glass->set(Prop::width, px(60));
    glass->set(Prop::height, px(40));
    glass->set(Prop::blur, px(3));
    glass->set(Prop::background, Value::color({255, 255, 255, 60}));
    glass->set(Prop::transition, Value::transitions(std::array{Transition{
                                     .duration = 0.1F, .delay = 0, .easing = easing::linear}}));
    Node *second = window.add(Type::box, stack);
    second->set(Prop::position, Value::choice(Position::absolute));
    second->set(Prop::left, px(70));
    second->set(Prop::top, px(50));
    second->set(Prop::width, px(90));
    second->set(Prop::height, px(12));
    second->set(Prop::blur, px(5));
    frame();
    check_picture();
    unsigned random = 1;
    for (int i = 0; i < 300; ++i) {
        for (unsigned count = random % 3 + 1; count > 0; --count) {
            random = random * 1103515245 + 12345;
            boxes[random / 65536 % boxes.size()]->set(
                Prop::background,
                Value::color({static_cast<std::uint8_t>(random >> 8), 100, 7, 255}));
        }
        if (i % 20 == 0) {
            glass->set(Prop::blur, px(i % 40 == 0 ? 0.F : 4.F));
            second->set(Prop::opacity, px(i % 60 == 0 ? 0.3F : 1.F));
        }
        frame(16ms);
        ASSERT_NO_FATAL_FAILURE(check_picture()) << i;
        ASSERT_FALSE(HasFailure()) << i;
    }
}

TEST_F(WithEffects, BlurThatFadesOutNeedsTheGpuUntilTheEnd) {
    Node *glass = box(50, 50, {255, 255, 255, 60});
    glass->set(Prop::blur, px(10));
    glass->set(Prop::transition, Value::transitions(std::array{Transition{
                                     .duration = 1, .delay = 0, .easing = easing::linear}}));
    frame();
    EXPECT_TRUE(window.tree.needs_gpu());
    glass->set(Prop::blur, px(0));
    frame();
    frame(500ms);
    EXPECT_TRUE(window.tree.needs_gpu());
    EXPECT_NEAR(effects.deviations.back(), 5, 0.01);
    frame(501ms);
    EXPECT_FALSE(window.tree.needs_gpu());
    // Also if the whole element leaves.
    glass->set(Prop::blur, px(10));
    glass->set(Prop::opacity, px(0), State::leave);
    frame();
    frame(2s);
    glass->remove();
    frame();
    frame(500ms);
    EXPECT_TRUE(window.tree.needs_gpu());
    EXPECT_NEAR(effects.deviations.back(), 5, 0.01) << "less of it, the more it is gone";
    check_picture();
    frame(501ms);
    frame();
    EXPECT_FALSE(window.tree.needs_gpu());
}

TEST_F(WithEffects, WithoutTheGpuTheFallbackCounts) {
    Node *glass = box(50, 50, {255, 255, 255, 60});
    glass->set(Prop::blur, px(10));
    glass->set(Prop::background, Value::color(red), State::fallback);
    frame();
    EXPECT_TRUE(window.tree.needs_gpu());
    EXPECT_FALSE(window.tree.gpu_reasons().empty());
    window.tree.set_gpu(false);
    frame();
    EXPECT_FALSE(window.tree.needs_gpu());
    EXPECT_TRUE(window.tree.gpu_reasons().empty());
    EXPECT_EQ(window.canvas.at(5, 5), red);
    window.tree.set_gpu(true);
    frame();
    EXPECT_TRUE(window.tree.needs_gpu());
    EXPECT_FALSE(glass->has_state(State::fallback));
}

TEST_F(WithEffects, BlurCanComeFromDefaults) {
    Defaults defaults;
    const auto use = [&] {
        window.tree.use(std::make_shared<Defaults>(defaults), Surface::bar);
        frame();
    };
    Node *button = window.add(Type::button);
    button->set(Prop::width, px(50));
    button->set(Prop::height, px(20));
    use();
    EXPECT_FALSE(window.tree.needs_gpu());
    defaults.set(Type::button, Prop::blur, px(4));
    defaults.blur_place = "look.lua:3";
    use();
    EXPECT_TRUE(window.tree.needs_gpu());
    EXPECT_EQ(effects.deviations.back(), 4);
    ASSERT_EQ(window.tree.gpu_reasons().size(), 1U);
    EXPECT_EQ(window.tree.gpu_reasons()[0].place, "look.lua:3");
    button->set(Prop::blur, px(0)); // the element has the last word
    frame();
    EXPECT_FALSE(window.tree.needs_gpu());
    button->unset(Prop::blur);
    frame();
    EXPECT_TRUE(window.tree.needs_gpu());
    // The config forbids it.
    defaults.parts.gpu.enabled = false;
    use();
    EXPECT_FALSE(window.tree.needs_gpu());
    EXPECT_TRUE(button->has_state(State::fallback));
    defaults.parts.gpu.enabled = true;
    defaults.set(Type::button, Prop::blur, px(0));
    EXPECT_FALSE(defaults.blurs());
    use();
    EXPECT_FALSE(window.tree.needs_gpu());
}

// Lists make rows in the middle of a frame, and things appear under the pointer.
TEST_F(WithEffects, WhatAppearsDuringAFrameHasItsFallbackAtOnce) {
    window.tree.set_gpu(false);
    Node *list = window.add(Type::list);
    list->set(Prop::width, px(50));
    list->set(Prop::height, px(40));
    list->set(Prop::row_height, px(20));
    list->set(Prop::count, px(3));
    list->set(Prop::on_row, window.note());
    window.fill = [&](Node &, std::size_t, Node &row) {
        Node *glass = box(50, 20, {255, 255, 255, 60}, &row);
        glass->set(Prop::blur, px(4));
        glass->set(Prop::background, Value::color(red), State::fallback);
    };
    frame();
    EXPECT_FALSE(window.tree.needs_gpu());
    EXPECT_EQ(window.canvas.at(5, 5), red);
    EXPECT_FALSE(window.frame_wanted);

    window.move(60, 60);
    Node *late = box(100, 60, blue);
    late->set(Prop::position, Value::choice(Position::absolute));
    late->set(Prop::left, px(55));
    late->set(Prop::top, px(40));
    late->set(Prop::blur, px(4), State::hover);
    late->set(Prop::background, Value::color(green), State::fallback);
    frame();
    EXPECT_TRUE(late->has_state(State::hover));
    EXPECT_FALSE(window.tree.needs_gpu());
    EXPECT_EQ(window.canvas.at(60, 60), green);
}

// Windows ask for this before they draw.
TEST_F(WithEffects, TheSizeOfTheContentCountsTheFallback) {
    window.tree.set_gpu(false);
    Node *node = shader("still");
    node->set(Prop::width, px(70), State::fallback);
    EXPECT_EQ(window.tree.content_size(0, 0).x, 70);
    window.tree.set_gpu(true);
    EXPECT_EQ(window.tree.content_size(0, 0).x, 40);
}

TEST_F(WithEffects, ShowsAnotherWindow) {
    int pixels = 0;
    effects.windows["abc"] = {.width = 80, .height = 40, .picture = &pixels};
    Node *node = window.add(Type::image);
    node->set(Prop::width, px(40));
    node->set(Prop::height, px(40));
    node->set(Prop::source, Value::text("window:abc"));
    node->set(Prop::background, Value::color(red), State::fallback);
    frame();
    EXPECT_FALSE(window.tree.needs_gpu()) << "this compositor cannot do it";
    EXPECT_EQ(window.canvas.at(5, 5), red);
    window.context.set_live_windows(true);
    frame();
    EXPECT_TRUE(window.tree.needs_gpu());
    EXPECT_EQ(effects.names.back(), "abc");
    EXPECT_EQ(effects.shown.back(), (paint::Rect{0, 10, 40, 20}));
    EXPECT_FALSE(frame(1s));
    window.context.live_changed(node->handle());
    EXPECT_TRUE(window.frame_wanted);
    EXPECT_TRUE(frame());
    effects.windows.clear(); // it was closed
    window.context.live_changed(node->handle());
    frame();
    EXPECT_TRUE(window.frame_wanted);
    frame();
    EXPECT_FALSE(window.tree.needs_gpu());
    EXPECT_EQ(window.canvas.at(5, 5), red);
}

TEST(StillPictureTest, FallsBackWhileThereIsNone) {
    Window window;
    window.context.set_window_pictures(true);
    auto *node = window.add(Type::image);
    node->set(Prop::width, px(40));
    node->set(Prop::height, px(20));
    node->set(Prop::source, Value::text("picture:mail"));
    node->set(Prop::source, Value::text("/mail.png"), State::fallback);
    node->set(Prop::refresh_every, px(3));
    window.frame();
    EXPECT_FALSE(node->has_state(State::fallback));
    EXPECT_FALSE(window.tree.needs_gpu());
    EXPECT_EQ(window.pictures.requests.back().source, "picture:mail");
    // The compositor has none.
    auto *mail = window.pictures.last;
    mail->gone = true;
    window.context.picture_changed(node->handle());
    window.frame();
    EXPECT_TRUE(node->has_state(State::fallback));
    EXPECT_EQ(window.pictures.requests.back().source, "/mail.png");
    const auto asked = window.pictures.requests.size();
    window.context.picture_changed(node->handle());
    window.frame();
    EXPECT_EQ(window.pictures.requests.size(), asked);
    EXPECT_FALSE(window.frame_wanted);
    // Later it has one.
    mail->gone = false;
    window.context.picture_changed(node->handle());
    window.frame();
    EXPECT_FALSE(node->has_state(State::fallback));
    EXPECT_EQ(window.pictures.requests.back().source, "picture:mail");
    EXPECT_FALSE(window.frame_wanted);
    // Where windows have no pictures, nobody is asked for one.
    window.context.set_window_pictures(false);
    node->set(Prop::source, Value::text("picture:other"));
    window.frame();
    EXPECT_TRUE(node->has_state(State::fallback));
    EXPECT_EQ(window.pictures.requests.back().source, "/mail.png");
}

TEST(StillPictureTest, AnotherWindowGetsItsChanceAtOnce) {
    Window window;
    window.context.set_window_pictures(true);
    window.pictures.lost = true;
    auto *node = window.add(Type::image);
    node->set(Prop::width, px(40));
    node->set(Prop::height, px(20));
    node->set(Prop::source, Value::text("picture:mail"));
    node->set(Prop::source, Value::text("/mail.png"), State::fallback);
    window.frame();
    window.frame();
    EXPECT_TRUE(node->has_state(State::fallback));
    window.pictures.lost = false;
    node->set(Prop::source, Value::text("picture:other"));
    window.frame();
    EXPECT_FALSE(node->has_state(State::fallback));
    EXPECT_EQ(window.pictures.requests.back().source, "picture:other");
}

TEST(StillPictureTest, HidingItMakesItTryAgain) {
    Window window;
    window.context.set_window_pictures(true);
    window.pictures.lost = true;
    auto *node = window.add(Type::image);
    node->set(Prop::width, px(40));
    node->set(Prop::height, px(20));
    node->set(Prop::source, Value::text("picture:mail"));
    window.frame();
    window.frame();
    EXPECT_TRUE(node->has_state(State::fallback));
    window.pictures.lost = false;
    node->set(Prop::visible, Value::boolean(false));
    window.frame();
    node->set(Prop::visible, Value::boolean(true));
    window.frame();
    EXPECT_FALSE(node->has_state(State::fallback));
}

} // namespace
} // namespace minnow::ui
