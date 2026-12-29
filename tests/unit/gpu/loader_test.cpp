#include "fake_module.hpp"
#include "gpu/gpu.hpp"

#include <dlfcn.h>
#include <fstream>
#include <gtest/gtest.h>
#include <iterator>
#include <memory>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

namespace minnow::gpu {
namespace {

using namespace std::chrono_literals;

const Reason clock_shader{Feature::shader, "bar.lua:12"};
const Reason menu_blur{Feature::blur, "menu.lua:3"};

// Whether any part of the file is in the memory of this program.
bool is_mapped(const std::string &file) {
    std::ifstream maps("/proc/self/maps");
    const std::string all(std::istreambuf_iterator<char>(maps), {});
    return all.contains(file);
}

class LoaderTest : public testing::Test {
  protected:
    static Gpu::Options options(Loop::Duration quiet = 1h) {
        return {.module = FAKE_MODULE, .quiet = quiet};
    }
    void until(const auto &condition) {
        const auto deadline = Loop::Clock::now() + 20s;
        while (!condition()) {
            if (Loop::Clock::now() > deadline) {
                throw std::runtime_error("nothing happened");
            }
            loop->turn(50ms);
        }
    }
    // Valid as long as the module is loaded.
    static FakeModule &fake() {
        void *library = dlopen(FAKE_MODULE, RTLD_NOW | RTLD_NOLOAD);
        if (library == nullptr) {
            throw std::runtime_error("the module is not loaded");
        }
        auto *find = reinterpret_cast<FakeModuleFunction *>(dlsym(library, "fake_module"));
        dlclose(library);
        return *find();
    }
    static std::string message_of(const Result<Device *> &result) {
        return result ? "it worked" : result.error().message;
    }

    std::unique_ptr<Loop> loop = std::move(*Loop::create());
};

TEST_F(LoaderTest, AskingForItCostsNothing) {
    Gpu gpu(*loop, options());
    const Gpu::Use use = gpu.use(clock_shader);
    EXPECT_FALSE(gpu.loaded());
    EXPECT_TRUE(gpu.reasons().empty());
    EXPECT_FALSE(is_mapped(FAKE_MODULE));
}

TEST_F(LoaderTest, KnowsWhyItWasLoaded) {
    Gpu gpu(*loop, options());
    Gpu::Use first = gpu.use(clock_shader), second = gpu.use(menu_blur);
    Gpu::Use third = gpu.use(clock_shader), idle = gpu.use({Feature::live_window});
    const auto device = first.device();
    ASSERT_TRUE(device) << device.error().message;
    EXPECT_EQ((*device)->name(), "fake");
    EXPECT_TRUE(gpu.loaded());
    EXPECT_TRUE(is_mapped(FAKE_MODULE));
    EXPECT_EQ(explain(gpu.reasons()), "a shader (bar.lua:12)");
    EXPECT_EQ(*second.device(), *device);
    EXPECT_EQ(*third.device(), *device);
    EXPECT_EQ(*first.device(), *device);
    EXPECT_EQ(fake().devices, 1);
    // The one that never used it is not a reason.
    EXPECT_EQ(explain(gpu.reasons()),
              "a shader (bar.lua:12) and blur inside a window (menu.lua:3)");
}

TEST(DefaultModule, IsWhereMinnowIsInstalled) {
    EXPECT_TRUE(Gpu::default_module().ends_with("/minnow/minnow-gpu.so")) << Gpu::default_module();
}

TEST(Explain, ListsEveryReason) {
    EXPECT_EQ(explain({}), "");
    const std::vector<Reason> reasons{{Feature::live_window}, clock_shader, menu_blur};
    EXPECT_EQ(explain(reasons), "a live picture of a window, a shader (bar.lua:12) and "
                                "blur inside a window (menu.lua:3)");
}

TEST_F(LoaderTest, UnloadsAfterAQuietTime) {
    Gpu gpu(*loop, options(1ms));
    {
        Gpu::Use first = gpu.use(clock_shader), second = gpu.use(menu_blur);
        ASSERT_TRUE(first.device());
        ASSERT_TRUE(second.device());
        first = {};
        // Still used by the second one, however long it takes.
        for (int i = 0; i < 3; i++) {
            loop->turn(3ms);
        }
        EXPECT_TRUE(gpu.loaded());
    }
    until([&] { return !gpu.loaded(); });
    EXPECT_FALSE(is_mapped(FAKE_MODULE));
    // For somebody who asks afterwards.
    EXPECT_EQ(gpu.reasons().size(), 2U);

    Gpu::Use again = gpu.use(menu_blur);
    EXPECT_TRUE(again.device());
    EXPECT_EQ(explain(gpu.reasons()), "blur inside a window (menu.lua:3)");
}

TEST_F(LoaderTest, StaysLoadedForAWhile) {
    Gpu gpu(*loop, options(1h));
    Gpu::Use use = gpu.use(clock_shader);
    const Device *const device = *use.device();
    use = {};
    loop->turn(1ms);
    EXPECT_TRUE(gpu.loaded());
    use = gpu.use(menu_blur);
    EXPECT_EQ(*use.device(), device);
    EXPECT_EQ(fake().devices, 1);
}

// Loading and unloading once a minute would cost more than it saves.
TEST_F(LoaderTest, StaysLoadedLongerWhenItIsNeededAgainSoon) {
    Gpu gpu(*loop, options(1min));
    const auto load_and_lose = [&] {
        Gpu::Use use = gpu.use(clock_shader);
        ASSERT_TRUE(use.device());
        fake().lost = true;
        gpu.check();
    };
    load_and_lose();
    EXPECT_EQ(gpu.quiet_time(), 1min);
    load_and_lose();
    EXPECT_EQ(gpu.quiet_time(), 4min);
    gpu.forgive();
    for (int i = 0; i < 3; i++) {
        load_and_lose();
    }
    EXPECT_EQ(gpu.quiet_time(), 1h);

    // Not if there was a long time in between.
    Gpu other(*loop, options(1ns));
    for (int i = 0; i < 2; i++) {
        Gpu::Use use = other.use(clock_shader);
        ASSERT_TRUE(use.device());
        EXPECT_EQ(other.quiet_time(), 1ns);
        use = {};
        until([&] { return !other.loaded(); });
    }
}

TEST_F(LoaderTest, FollowsTheSettings) {
    Gpu gpu(*loop, options());
    Settings settings{.enabled = true,
                      .unload_after = 60,
                      .unload_after_at_most = 100,
                      .rest_after = 5,
                      .resets = 1,
                      .texture_memory = 64,
                      .shader_size = 20000};
    gpu.use(settings);
    EXPECT_EQ(gpu.quiet_time(), 1min);
    const auto load = [&] { return gpu.use(clock_shader); };
    Gpu::Use use = load();
    ASSERT_TRUE(use.device());
    use = {};
    settings.unload_after = 0;
    gpu.use(settings); // counts for a driver that is waiting for its end, too
    until([&] { return !gpu.loaded(); });
    settings.unload_after = 60;
    gpu.use(settings);
    use = load();
    ASSERT_TRUE(use.device());
    EXPECT_EQ(gpu.quiet_time(), 100s) << "not longer than the config allows";
    fake().lost = true;
    gpu.check();
    use = {};
    use = load();
    EXPECT_FALSE(use.device()) << "one reset is enough";
}

TEST_F(LoaderTest, KeepsTheModuleAfterManyLoads) {
    {
        Gpu gpu(*loop, options(1ns));
        for (int i = 1; i <= 40; i++) {
            Gpu::Use use = gpu.use(clock_shader);
            const auto device = use.device();
            ASSERT_TRUE(device) << device.error().message;
            EXPECT_EQ(fake().devices, 1);
            use = {};
            until([&] { return !gpu.loaded(); });
            if (i < 10) {
                EXPECT_FALSE(is_mapped(FAKE_MODULE));
            } else if (i > 30) {
                EXPECT_EQ(fake().devices, 0);
            }
        }
    }
    EXPECT_FALSE(is_mapped(FAKE_MODULE));
}

// Each time costs the same, whether there is a driver or not.
TEST_F(LoaderTest, KeepsTheModuleAfterManyFailures) {
    {
        Gpu::Options broken = options();
        broken.device.texture_limit = 0;
        Gpu gpu(*loop, broken);
        for (int i = 1; i <= 40; i++) {
            Gpu::Use use = gpu.use(clock_shader);
            EXPECT_EQ(message_of(use.device()), "There is no graphics card");
            EXPECT_FALSE(gpu.loaded());
            if (i < 10 || i > 30) {
                EXPECT_EQ(is_mapped(FAKE_MODULE), i > 30) << i;
            }
        }
    }
    EXPECT_FALSE(is_mapped(FAKE_MODULE));
}

TEST_F(LoaderTest, CanBeMoved) {
    Gpu gpu(*loop, options(1ms));
    Gpu::Use first = gpu.use(clock_shader);
    ASSERT_TRUE(first.device());
    Gpu::Use second = std::move(first);
    // NOLINTNEXTLINE(bugprone-use-after-move,clang-analyzer-cplusplus.Move)
    EXPECT_FALSE(first.device());
    EXPECT_TRUE(second.device());
    first = std::move(second);
    EXPECT_TRUE(first.device());
    first = {};
    until([&] { return !gpu.loaded(); });
}

TEST_F(LoaderTest, SurvivesAModuleThatDoesNotWork) {
    const std::vector<std::pair<std::string, std::string>> cases = {
        {"/nowhere/minnow-gpu.so", "Could not load the graphics driver: /nowhere/minnow-gpu.so"},
        {"libm.so.6", "libm.so.6 is not a part of Minnow"},
        {OLD_MODULE, "belongs to another version of Minnow (0.0.0)"},
    };
    for (const auto &[file, expected] : cases) {
        Gpu gpu(*loop, {.module = file});
        Gpu::Use use = gpu.use(clock_shader);
        for (int i = 0; i < 2; i++) {
            EXPECT_TRUE(message_of(use.device()).contains(expected)) << message_of(use.device());
            EXPECT_FALSE(gpu.loaded());
        }
    }
    EXPECT_FALSE(is_mapped(OLD_MODULE));
}

TEST_F(LoaderTest, SurvivesAMissingDriver) {
    Gpu::Options broken = options();
    broken.device.texture_limit = 0;
    Gpu gpu(*loop, broken);
    Gpu::Use use = gpu.use(clock_shader);
    EXPECT_EQ(message_of(use.device()), "There is no graphics card");
    EXPECT_FALSE(gpu.loaded());
    EXPECT_FALSE(is_mapped(FAKE_MODULE));
}

TEST_F(LoaderTest, TellsEverybodyWhenTheGpuIsLost) {
    Gpu gpu(*loop, options());
    Gpu::Use first = gpu.use(clock_shader), second = gpu.use(menu_blur);
    ASSERT_TRUE(first.device());
    ASSERT_TRUE(second.device());
    std::vector<std::string> heard;
    const auto listener =
        gpu.on_lost.listen([&](const Error &error) { heard.push_back(error.message); });
    gpu.check();
    fake().lost = true;
    gpu.check();
    gpu.check();
    EXPECT_TRUE(heard.empty()) << "somebody may be painting";
    EXPECT_FALSE(first.device());
    until([&] { return !heard.empty(); });
    loop->turn(1ms);
    EXPECT_EQ(heard, std::vector<std::string>{
                         "The graphics driver has reset the GPU, which was used for a shader "
                         "(bar.lua:12) and blur inside a window (menu.lua:3)"});

    // It has to go before it can come back.
    first = gpu.use(clock_shader);
    EXPECT_EQ(message_of(first.device()), "The GPU was reset");
    second = {};
    EXPECT_FALSE(gpu.loaded());
    EXPECT_FALSE(is_mapped(FAKE_MODULE));
    EXPECT_TRUE(first.device());
}

TEST_F(LoaderTest, GivesUpWhenTheGpuIsLostAgainAndAgain) {
    Gpu gpu(*loop, options());
    for (int i = 0; i < 3; i++) {
        Gpu::Use use = gpu.use(clock_shader);
        ASSERT_TRUE(use.device()) << i;
        fake().lost = true;
        gpu.check();
    }
    Gpu::Use use = gpu.use(menu_blur);
    EXPECT_EQ(message_of(use.device()),
              "The GPU was reset 3 times, so Minnow does not use it any more. The last time it "
              "was used for a shader (bar.lua:12)");
    EXPECT_FALSE(gpu.loaded());
    gpu.forgive();
    EXPECT_TRUE(use.device());
}

} // namespace
} // namespace minnow::gpu
