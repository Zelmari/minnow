#include "desktop/backend.hpp"
#include "desktop/window_picture.hpp"

#include "base/limits.hpp"
#include "capture_server.hpp"
#include "server.hpp"
#include "window_server.hpp"

#include <optional>

namespace minnow::desktop {
namespace {

using namespace std::chrono_literals;

// Takes pictures of one window from a compositor that does what the test says.
class CaptureTest : public SocketTest {
  protected:
    CaptureTest() {
        connection = std::move(*wayland::Connection::connect(*loop, compositor->connect()));
        until([&] { return connection->ready(); });
        backend = std::make_unique<WaylandBackend>(desktop, *connection,
                                                   [](const char *) { return nullptr; });
        windows = desktop.hold(Desktop::Part::windows);
        settle();
        window = &server.open("app", "app", "id-1");
        settle();
    }
    ~CaptureTest() override {
        windows = {};
        picture.reset();
        backend.reset();
        connection.reset();
        EXPECT_EQ(compositor->faults, std::vector<std::string>());
        compositor->die();
    }
    void settle() {
        for (int i = 0; i < 6; ++i) {
            bool done = false;
            connection->after_sync([&] { done = true; });
            until([&] { return done; });
        }
    }
    // Asks for a picture, and returns it if one comes.
    std::shared_ptr<const Pixels> take(int width, int height) {
        if (!picture) {
            picture = std::make_unique<WindowPicture>(desktop, *loop, *desktop.windows().front());
        }
        hold = Source::Hold(*picture);
        const auto before = picture->name();
        EXPECT_TRUE(picture->take(width, height));
        const auto end = Loop::Clock::now() + 400ms;
        while (picture->name() == before && Loop::Clock::now() < end) {
            loop->turn(20ms);
        }
        settle();
        return picture->name() == before ? nullptr
                                         : Picture::find(picture->name())->content().pixels;
    }
    void expect_all_freed() const {
        EXPECT_EQ(capture.session, nullptr);
        EXPECT_EQ(capture.frame, nullptr);
    }

    Reactor reactor{*loop};
    std::unique_ptr<test::Compositor> compositor = std::make_unique<test::Compositor>(*loop);
    test::WindowServer server{*compositor};
    test::CaptureServer capture{*compositor};
    std::unique_ptr<wayland::Connection> connection;
    Desktop desktop{*loop};
    std::unique_ptr<WaylandBackend> backend;
    Source::Hold windows;
    test::WindowServer::Window *window = nullptr;
    std::unique_ptr<WindowPicture> picture;
    Source::Hold hold;
};

TEST_F(CaptureTest, IsSmallAndHasTheRightColors) {
    ASSERT_TRUE(desktop.supports(Feature::picture));
    const auto pixels = take(100, 100);
    ASSERT_TRUE(pixels);
    EXPECT_EQ(pixels->width, 100);
    EXPECT_EQ(pixels->height, 50);
    EXPECT_EQ(pixels->data.at(25 * 100 + 10), 0xff8040c0);
    EXPECT_EQ(pixels->data.at(25 * 100 + 90), 0xff000000);
    EXPECT_EQ(capture.used_format, WL_SHM_FORMAT_ARGB8888) << "it may be transparent";
    EXPECT_EQ(capture.captures, 1);
    expect_all_freed();
}

TEST_F(CaptureTest, WithoutAlphaItIsOpaque) {
    capture.formats = {WL_SHM_FORMAT_RGB565, WL_SHM_FORMAT_XRGB8888};
    capture.color = 0x00102030;
    const auto pixels = take(400, 200);
    ASSERT_TRUE(pixels);
    EXPECT_EQ(pixels->width, 400);
    EXPECT_EQ(pixels->data.at(0), 0xff102030);
}

TEST_F(CaptureTest, FollowsAWindowThatChangesItsSize) {
    int changes = 2;
    capture.on_capture = [&] {
        if (changes-- > 0) {
            capture.width += 100;
            capture.send_constraints();
            capture.fail(EXT_IMAGE_COPY_CAPTURE_FRAME_V1_FAILURE_REASON_BUFFER_CONSTRAINTS);
        } else {
            capture.send_picture();
        }
    };
    const auto pixels = take(0, 100);
    ASSERT_TRUE(pixels);
    EXPECT_EQ(pixels->width, 300);
    EXPECT_EQ(capture.captures, 3);
    // But not forever.
    changes = 1000;
    EXPECT_FALSE(take(0, 100));
    EXPECT_LT(capture.captures, 10);
    expect_all_freed();
}

TEST_F(CaptureTest, GivesUpWhenItCannotWork) {
    const std::vector<std::function<void()>> troubles{
        [&] { capture.fail(EXT_IMAGE_COPY_CAPTURE_FRAME_V1_FAILURE_REASON_UNKNOWN); },
        [&] { capture.fail(EXT_IMAGE_COPY_CAPTURE_FRAME_V1_FAILURE_REASON_STOPPED); },
        [&] { ext_image_copy_capture_session_v1_send_stopped(capture.session); },
        [&] { capture.send_picture(WL_OUTPUT_TRANSFORM_90); },
    };
    for (const auto &trouble : troubles) {
        capture.on_capture = trouble;
        EXPECT_FALSE(take(100, 100));
        expect_all_freed();
    }
    const int before = capture.captures;
    capture.on_capture = {};
    for (const auto &[width, height] :
         {std::pair(0, 100), std::pair(100, 0), std::pair(65536, 65536), std::pair(-1, -1)}) {
        capture.width = width;
        capture.height = height;
        EXPECT_FALSE(take(100, 100)) << width << "x" << height;
        expect_all_freed();
    }
    capture.width = capture.height = 100;
    capture.formats = {WL_SHM_FORMAT_RGB565};
    EXPECT_FALSE(take(100, 100));
    EXPECT_EQ(capture.captures, before);
    // The next one works.
    capture.formats = {WL_SHM_FORMAT_ARGB8888};
    EXPECT_TRUE(take(100, 100));
}

TEST_F(CaptureTest, SilenceEndsAfterAWhile) {
    capture.on_capture = [] {};
    EXPECT_FALSE(take(100, 100));
    EXPECT_NE(capture.session, nullptr);
    until([&] { return capture.session == nullptr; });
    expect_all_freed();
}

TEST_F(CaptureTest, TheWindowMayCloseMeanwhile) {
    capture.on_capture = [] {};
    EXPECT_FALSE(take(100, 100));
    hold = {};
    picture.reset();
    server.close(*window);
    settle();
    expect_all_freed();
    EXPECT_TRUE(desktop.windows().empty());
}

} // namespace
} // namespace minnow::desktop
