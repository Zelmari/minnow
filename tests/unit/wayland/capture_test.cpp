#include "wayland/capture.hpp"

#include "ext-foreign-toplevel-list-v1-client.h"
#include "fixture.hpp"
#include "wayland/protocols.hpp"

namespace minnow::wayland {
namespace {

using Fault = test::Program::Fault;

constexpr std::uint32_t violet = 0xff8040c0, dark = 0xff000000;

// Takes pictures of one window from a compositor that does what the test says.
class CaptureTest : public WaylandTest {
  protected:
    struct Seen {
        std::vector<std::uint32_t> pixels;
        Size size;
        bool opaque, swapped;
        std::uint32_t transform;
        std::uint32_t at(int x, int y) const {
            return pixels.at(static_cast<std::size_t>(y) * static_cast<std::size_t>(size.width) +
                             static_cast<std::size_t>(x));
        }
    };

    void SetUp() override {
        WaylandTest::SetUp();
        program = &compositor->add_program(
            {.identifier = "one", .size = {400, 200}, .color = violet, .right = dark});
        settle();
        static constexpr ext_foreign_toplevel_list_v1_listener events{
            .toplevel = Callback<added>::call,
            .finished = ignore,
        };
        list.reset(connection->bind<ext_foreign_toplevel_list_v1>(
            ext_foreign_toplevel_list_v1_interface, 1));
        ASSERT_NE(list, nullptr);
        ext_foreign_toplevel_list_v1_add_listener(list.get(), &events, this);
        settle();
        ASSERT_NE(toplevel, nullptr);
    }
    void TearDown() override {
        capture.reset();
        settle();
        EXPECT_EQ(compositor->running_captures(), 0U);
        toplevel.reset();
        list.reset();
        WaylandTest::TearDown();
    }
    static void added(CaptureTest &self, ext_foreign_toplevel_handle_v1 *object) {
        static constexpr ext_foreign_toplevel_handle_v1_listener events{
            .closed = ignore,
            .done = ignore,
            .title = ignore,
            .app_id = ignore,
            .identifier = ignore,
        };
        self.toplevel.reset(object);
        ext_foreign_toplevel_handle_v1_add_listener(object, &events, nullptr);
    }

    // Whether there was an answer. It is in `seen` or in `problem`.
    bool take() {
        seen.reset();
        problem.clear();
        answers = 0;
        // The answer may come after this returns.
        auto created = Capture::window(
            *connection, toplevel.get(), [this](const Result<Capture::Image> &image) {
                ++answers;
                if (image) {
                    const auto count = static_cast<std::size_t>(image->size.width) *
                                       static_cast<std::size_t>(image->size.height);
                    seen = {.pixels = {image->pixels, image->pixels + count},
                            .size = image->size,
                            .opaque = image->opaque,
                            .swapped = image->swapped,
                            .transform = image->transform};
                } else {
                    problem = image.error().message;
                }
                capture.reset(); // as everybody does
            });
        EXPECT_TRUE(created) << created.error().message;
        EXPECT_EQ(answers, 0);
        capture = std::move(*created);
        settle();
        settle();
        EXPECT_LE(answers, 1);
        return answers == 1;
    }

    test::Program *program = nullptr;
    Owned<ext_foreign_toplevel_list_v1> list;
    Owned<ext_foreign_toplevel_handle_v1> toplevel;
    std::unique_ptr<Capture> capture;
    std::optional<Seen> seen;
    std::string problem;
    int answers = 0;
};

TEST_F(CaptureTest, HasTheRightPixels) {
    program->shm_formats = {WL_SHM_FORMAT_RGB565, WL_SHM_FORMAT_XRGB8888, WL_SHM_FORMAT_ARGB8888};
    ASSERT_TRUE(take());
    ASSERT_TRUE(seen) << problem;
    EXPECT_EQ(seen->size, (Size{400, 200}));
    EXPECT_EQ(seen->at(0, 0), violet);
    EXPECT_EQ(seen->at(199, 199), violet);
    EXPECT_EQ(seen->at(200, 0), dark);
    EXPECT_FALSE(seen->opaque) << "it may be transparent";
    EXPECT_EQ(program->captures, 1);
    program->shm_formats = {WL_SHM_FORMAT_RGB565, WL_SHM_FORMAT_XRGB8888};
    program->transform = WL_OUTPUT_TRANSFORM_90;
    ASSERT_TRUE(take());
    ASSERT_TRUE(seen) << problem;
    EXPECT_TRUE(seen->opaque);
    EXPECT_EQ(seen->transform, std::uint32_t{WL_OUTPUT_TRANSFORM_90});
}

TEST_F(CaptureTest, TakesTheCommonFormats) {
    struct Case {
        std::uint32_t format;
        bool opaque, swapped;
        std::uint32_t left, right;
    };
    for (const auto &[format, opaque, swapped, left, right] :
         {Case{WL_SHM_FORMAT_ARGB8888, false, false, violet, dark},
          Case{WL_SHM_FORMAT_ABGR8888, false, true, 0xffc04080, dark},
          Case{WL_SHM_FORMAT_XRGB8888, true, false, 0x8040c0, 0},
          Case{WL_SHM_FORMAT_XBGR8888, true, true, 0xc04080, 0}}) {
        SCOPED_TRACE(format);
        program->shm_formats = {WL_SHM_FORMAT_RGB565, format, WL_SHM_FORMAT_XRGB2101010};
        ASSERT_TRUE(take());
        ASSERT_TRUE(seen) << problem;
        EXPECT_EQ(seen->opaque, opaque);
        EXPECT_EQ(seen->swapped, swapped);
        EXPECT_EQ(seen->at(0, 0), left);
        EXPECT_EQ(seen->at(399, 199), right);
    }
    // Alpha comes first, then the order that needs no conversion.
    program->shm_formats = {WL_SHM_FORMAT_XBGR8888, WL_SHM_FORMAT_XRGB8888, WL_SHM_FORMAT_ABGR8888};
    ASSERT_TRUE(take());
    ASSERT_TRUE(seen) << problem;
    EXPECT_FALSE(seen->opaque);
    program->shm_formats = {WL_SHM_FORMAT_XBGR8888, WL_SHM_FORMAT_XRGB8888};
    ASSERT_TRUE(take());
    ASSERT_TRUE(seen) << problem;
    EXPECT_FALSE(seen->swapped);
}

TEST_F(CaptureTest, FollowsAWindowThatChangesItsSize) {
    program->fault = Fault::silent;
    EXPECT_FALSE(take());
    // The buffer on its way has the old size.
    program->fault = Fault::wrong_buffer;
    compositor->change_program(*program, violet, {300, 100});
    settle();
    ASSERT_TRUE(seen) << problem;
    EXPECT_EQ(seen->size, (Size{300, 100}));
    EXPECT_EQ(program->asked, 2);
    // But not forever.
    program->fault = Fault::wrong_buffer;
    program->always = true;
    ASSERT_TRUE(take());
    EXPECT_EQ(problem, "The window keeps changing its size");
    EXPECT_LT(program->asked, 10);
}

TEST_F(CaptureTest, SaysWhyThereIsNone) {
    program->fault = Fault::unknown;
    ASSERT_TRUE(take());
    EXPECT_EQ(problem, "The compositor could not take a picture of the window");
    program->fault = Fault::stopped;
    ASSERT_TRUE(take());
    EXPECT_EQ(problem, "The window is gone");
    const int asked = program->asked;
    for (const Size size :
         {Size{0, 100}, Size{100, 0}, Size{65536, 65536}, Size{-1, -1}, Size{8193, 10}}) {
        program->size = size;
        ASSERT_TRUE(take());
        EXPECT_EQ(problem, "The window is too large for a picture, or has no size");
    }
    program->size = {100, 100};
    for (const auto &formats : {std::vector<std::uint32_t>{}, {WL_SHM_FORMAT_RGB565}}) {
        program->shm_formats = formats;
        ASSERT_TRUE(take());
        EXPECT_EQ(problem, "The compositor only offers pictures of windows in unknown formats");
    }
    EXPECT_EQ(program->asked, asked);
    program->shm_formats = {WL_SHM_FORMAT_ARGB8888};
    ASSERT_TRUE(take());
    EXPECT_TRUE(seen) << problem;
}

TEST_F(CaptureTest, ClosingTheWindowEndsIt) {
    program->fault = Fault::silent;
    EXPECT_FALSE(take());
    EXPECT_EQ(compositor->running_captures(), 1U);
    compositor->remove_program(*program);
    settle();
    EXPECT_EQ(problem, "The window is gone");
    // Also if it was gone before.
    ASSERT_TRUE(take());
    EXPECT_EQ(problem, "The window is gone");
}

TEST_F(CaptureTest, WaitsUntilItMayUseTheMemory) {
    std::vector<std::size_t> asked;
    bool allowed = false;
    auto created = Capture::window(
        *connection, toplevel.get(), [&](const Result<Capture::Image> &) { seen.emplace(); },
        [&](std::size_t bytes) {
            asked.push_back(bytes);
            return allowed;
        });
    ASSERT_TRUE(created) << created.error().message;
    capture = std::move(*created);
    settle();
    EXPECT_EQ(asked, (std::vector<std::size_t>{400U * 200 * 4}));
    EXPECT_EQ(capture->waiting(), 400U * 200 * 4);
    EXPECT_EQ(program->asked, 0);
    // A new size changes nothing while it waits.
    compositor->change_program(*program, violet, {300, 100});
    settle();
    EXPECT_EQ(asked.size(), 1U);
    allowed = true;
    capture->go_on();
    settle();
    EXPECT_EQ(capture->waiting(), 0U);
    EXPECT_EQ(asked.back(), 300U * 100 * 4);
    EXPECT_TRUE(seen);
    EXPECT_EQ(program->captures, 1);
}

TEST_F(CaptureTest, CanBeGivenUp) {
    program->fault = Fault::silent;
    EXPECT_FALSE(take());
    capture.reset();
    compositor->change_program(*program, dark, {300, 100});
    settle();
    EXPECT_EQ(compositor->running_captures(), 0U);
    EXPECT_FALSE(seen);
}

} // namespace
} // namespace minnow::wayland
