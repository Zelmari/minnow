// Windows with the real module and the driver's software renderer.
#include "gpu/window.hpp"
#include "unit/wayland/fixture.hpp"

#include <functional>
#include <memory>
#include <optional>

namespace minnow::gpu {
namespace {

using wayland::Frame, wayland::LayerWindow;

class Owner final : public wayland::Owner {
  public:
    void paint(const Frame &frame) override {
        ++painted;
        canvas = buffers->canvas();
        ASSERT_NE(canvas, nullptr);
        canvas->clear({0, 0, frame.size.width, frame.size.height}, {0, 0, 255});
        if (draw) {
            draw();
        }
    }
    WindowBuffers *buffers = nullptr;
    gpu::Canvas *canvas = nullptr;
    std::function<void()> draw;
};

class RealWindowTest : public wayland::WaylandTest {
  protected:
    void SetUp() override {
        WaylandTest::SetUp();
        compositor->dmabufs.modifiers.clear(); // this renderer cannot share pictures
        gpu.emplace(*loop,
                    Gpu::Options{.module = MINNOW_BUILT_GPU_MODULE, .device = {.software = true}});
        sharing.emplace(*connection, *gpu);
    }
    void TearDown() override {
        sharing.reset();
        gpu.reset();
        WaylandTest::TearDown();
    }
    std::unique_ptr<LayerWindow> show(Owner &owner) {
        auto window = std::make_unique<LayerWindow>(*connection, owner, bar());
        owner.window = window.get();
        use_gpu(owner);
        EXPECT_TRUE(window->show());
        settle();
        return window;
    }
    void use_gpu(Owner &owner) {
        auto buffers = std::make_unique<WindowBuffers>(*sharing, Reason{Feature::shader, "test"});
        owner.buffers = buffers.get();
        owner.window->set_buffers(std::move(buffers));
    }

    std::optional<Gpu> gpu;
    std::optional<Sharing> sharing;
};

// The owner may do that, and then go on drawing.
TEST_F(RealWindowTest, CanBeHiddenWhileItIsPainted) {
    // Another window may keep the driver busy, or not.
    for (const bool alone : {true, false}) {
        Owner other, owner;
        const auto window = alone ? nullptr : show(other);
        owner.draw = [&] {
            owner.canvas->push_opacity({0, 0, 50, 20}, 0.5F);
            owner.canvas->clear({0, 0, 50, 20}, {255, 0, 0});
            owner.window->hide();
            owner.canvas->clear({0, 0, 50, 20}, {255, 0, 0});
            owner.canvas->pop();
        };
        const auto hidden = show(owner);
        EXPECT_EQ(owner.painted, 1);
        if (!alone) {
            other.changes.damage.add({0, 0, 10, 10});
            window->request_frame();
            settle();
            EXPECT_EQ(other.painted, 2);
        }
        owner.draw = nullptr;
        EXPECT_TRUE(hidden->show());
        settle();
        EXPECT_EQ(owner.painted, 2);
        EXPECT_EQ(compositor->window(alone ? 0 : 1)->pixel(3, 3), 0xff0000ffU);
    }
    EXPECT_TRUE(problems.empty());
}

TEST_F(RealWindowTest, CanGetOtherBuffersWhileItIsPainted) {
    Owner owner;
    owner.draw = [&] {
        owner.draw = nullptr;
        owner.canvas->push_opacity({0, 0, 50, 20}, 0.5F);
        use_gpu(owner);
        owner.canvas->clear({0, 0, 50, 20}, {255, 0, 0});
        owner.canvas->pop();
    };
    const auto window = show(owner);
    EXPECT_EQ(owner.painted, 2);
    EXPECT_EQ(compositor->window()->pixel(3, 3), 0xff0000ffU);
}

} // namespace
} // namespace minnow::gpu
