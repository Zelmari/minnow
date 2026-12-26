#include "desktop/window_picture.hpp"

#include <functional>
#include <gtest/gtest.h>
#include <memory>
#include <string>
#include <vector>

namespace minnow::desktop {
namespace {

using namespace std::chrono_literals;

// Answers when the test says so.
class Camera final : public Desktop::Backend {
  public:
    struct Request {
        std::string title;
        int width, height;
        Desktop::PictureTaken done;
        std::weak_ptr<void> running;
    };
    void start(Desktop::Part) override {}
    void stop(Desktop::Part) noexcept override {}
    void focus(Window &) override {}
    void close(Window &) override {}
    void set_minimized(Window &, bool) override {}
    void set_maximized(Window &, bool) override {}
    void set_fullscreen(Window &, bool) override {}
    void move(Window &, Workspace &) override {}
    void activate(Workspace &) override {}
    Result<std::shared_ptr<void>> take_picture(Window &window, int width, int height,
                                               Desktop::PictureTaken done) override {
        if (broken) {
            return failure("broken");
        }
        auto running = std::make_shared<int>();
        requests.push_back({window.title, width, height, std::move(done), running});
        return running;
    }
    void answer(std::uint32_t color) {
        const auto done = std::move(requests.back().done);
        done(std::make_shared<const Pixels>(1, 1, std::vector{color}));
    }

    std::vector<Request> requests;
    bool broken = false;
};

class Reader final : public Effect {
  public:
    explicit Reader(WindowPicture &picture) : picture_(picture) {}
    std::string name;
    int runs = 0;

  private:
    void run() override {
        ++runs;
        name = picture_.name();
    }
    WindowPicture &picture_;
};

class WindowPictureTest : public testing::Test {
  protected:
    void SetUp() override {
        desktop.set_backend(&camera);
        desktop.set_supported(Feature::picture, true);
        window = &desktop.add_window();
        desktop.set<&Window::title>(*window, "app");
        picture = std::make_unique<WindowPicture>(desktop, *loop, *window);
    }
    void TearDown() override {
        scope.clear();
        picture.reset();
        Reactor::stop_unused_services();
        desktop.set_backend(nullptr);
        EXPECT_EQ(Reactor::edges(), 0U);
    }
    void identify() {
        desktop.set<&Window::identifier>(*window, "id");
        Reactor::run_effects();
    }
    static std::uint32_t color(const std::string &name) {
        const auto found = Picture::find(name);
        return found ? found->content().pixels->data.at(0) : 0;
    }

    std::unique_ptr<Loop> loop = std::move(*Loop::create());
    Reactor reactor{*loop};
    Desktop desktop{*loop};
    Camera camera;
    Window *window = nullptr;
    std::unique_ptr<WindowPicture> picture;
    Scope scope;
};

TEST_F(WindowPictureTest, IsTakenOnlyWhenAsked) {
    identify();
    auto &reader = scope.add<Reader>(*picture);
    EXPECT_EQ(reader.name, "");
    EXPECT_TRUE(camera.requests.empty());
    ASSERT_TRUE(picture->take(200, 120));
    ASSERT_EQ(camera.requests.size(), 1U);
    EXPECT_EQ(camera.requests[0].title, "app");
    EXPECT_EQ(camera.requests[0].width, 200);
    EXPECT_EQ(camera.requests[0].height, 120);
    camera.answer(0xff112233);
    EXPECT_TRUE(camera.requests[0].running.expired()) << "it still captures";
    Reactor::run_effects();
    EXPECT_EQ(reader.runs, 2);
    EXPECT_EQ(color(reader.name), 0xff112233);

    // The old one stays until the new one is there.
    const auto old = reader.name;
    ASSERT_TRUE(picture->take(200, 120));
    Reactor::run_effects();
    EXPECT_EQ(color(reader.name), 0xff112233);
    camera.answer(0xff445566);
    Reactor::run_effects();
    EXPECT_EQ(color(reader.name), 0xff445566);
    EXPECT_NE(reader.name, old) << "nobody would notice the new one";
    EXPECT_EQ(Picture::find(old), nullptr);
}

TEST_F(WindowPictureTest, WaitsUntilItIsClearWhichWindowItIs) {
    ASSERT_TRUE(picture->take(10, 10));
    Reactor::run_effects();
    EXPECT_TRUE(camera.requests.empty());
    identify();
    EXPECT_EQ(camera.requests.size(), 1U);
    // Asking again replaces what is on its way.
    ASSERT_TRUE(picture->take(20, 20));
    ASSERT_EQ(camera.requests.size(), 2U);
    EXPECT_TRUE(camera.requests[0].running.expired());
    EXPECT_EQ(camera.requests[1].width, 20);
}

TEST_F(WindowPictureTest, IsFreedWhenNobodyReadsIt) {
    identify();
    ASSERT_TRUE(picture->take(10, 10));
    camera.answer(0xffffffff);
    // It waits a little for its first reader.
    auto &reader = scope.add<Reader>(*picture);
    const auto name = reader.name;
    EXPECT_NE(Picture::find(name), nullptr);
    Reactor::stop_unused_services();
    EXPECT_NE(Picture::find(name), nullptr);
    scope.clear();
    Reactor::stop_unused_services();
    EXPECT_EQ(Picture::find(name), nullptr);
    EXPECT_EQ(scope.add<Reader>(*picture).name, "");
}

TEST_F(WindowPictureTest, IsFreedIfNobodyEverReadsIt) {
    identify();
    ASSERT_TRUE(picture->take(10, 10));
    auto pixels = std::make_shared<const Pixels>(1, 1, std::vector{0xffffffffU});
    const std::weak_ptr<const Pixels> kept = pixels;
    const auto done = std::move(camera.requests.back().done);
    done(std::move(pixels));
    EXPECT_FALSE(kept.expired());
    Reactor::stop_unused_services();
    EXPECT_TRUE(kept.expired());
}

TEST_F(WindowPictureTest, FailuresLeaveTheOldOne) {
    identify();
    auto &reader = scope.add<Reader>(*picture);
    ASSERT_TRUE(picture->take(10, 10));
    camera.answer(0xff000001);
    ASSERT_TRUE(picture->take(10, 10));
    const auto done = std::move(camera.requests.back().done);
    done(failure("no"));
    EXPECT_TRUE(camera.requests.back().running.expired());
    camera.broken = true;
    ASSERT_TRUE(picture->take(10, 10));
    Reactor::run_effects();
    EXPECT_EQ(color(reader.name), 0xff000001);
    desktop.set_supported(Feature::picture, false);
    EXPECT_FALSE(picture->take(10, 10));
}

TEST_F(WindowPictureTest, TheWindowMayGoMeanwhile) {
    identify();
    ASSERT_TRUE(picture->take(10, 10));
    picture.reset();
    EXPECT_TRUE(camera.requests[0].running.expired());
    picture = std::make_unique<WindowPicture>(desktop, *loop, *window);
}

} // namespace
} // namespace minnow::desktop
