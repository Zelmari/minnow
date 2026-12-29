#include "fixture.hpp"

#include <random>
#include <sys/mman.h>

namespace minnow::wayland {
namespace {

class WindowTest : public WaylandTest {
  protected:
    using Release = test::Compositor::Release;
    test::Surface &surface(std::size_t index = 0) { return *compositor->window(index); }

    // Popups that open below a button.
    static Popup::Options menu(Size size = {100, 80}) {
        return {.size = size, .anchor = {200, 0, 50, 30}};
    }
    std::unique_ptr<Popup> popup(Window &parent, Owner &owner, Popup::Options options) {
        auto window = std::make_unique<Popup>(parent, owner, options);
        owner.window = window.get();
        const auto shown = window->show();
        EXPECT_TRUE(shown) << shown.error().message;
        return window;
    }
};

// Layer windows

TEST_F(WindowTest, ABarAppearsWithItsFirstFrame) {
    Owner owner;
    const auto window = show(owner, bar());
    ASSERT_EQ(compositor->window_count(), 1U);
    EXPECT_TRUE(surface().mapped);
    EXPECT_EQ(surface().layer.name, "bar");
    EXPECT_EQ(surface().layer.layer, 2U);
    EXPECT_EQ(surface().layer.anchors, 1U | 4U | 8U);
    EXPECT_EQ(surface().layer.zone, 30);
    EXPECT_EQ(surface().layer.keyboard, 0U);
    EXPECT_EQ(window->size(), (Size{1920, 30}));
    expect_picture(surface(), owner);
    EXPECT_EQ(owner.painted, 1);
    EXPECT_EQ(owner.resizes, 1);
    // One commit asks for a size, the other shows the picture.
    EXPECT_EQ(surface().commits, 2);
}

TEST_F(WindowTest, NothingHappensWhenNothingChanges) {
    Owner owner;
    const auto window = show(owner, bar());
    settle();
    const int commits = surface().commits;
    const int prepared = owner.prepared;
    window->request_frame(); // but there is no damage
    settle();
    EXPECT_EQ(owner.prepared, prepared + 1);
    EXPECT_EQ(owner.painted, 1);
    EXPECT_EQ(surface().commits, commits);
    EXPECT_TRUE(surface().frames.empty());
    loop->turn(0ms);
    const auto before = Loop::Clock::now();
    loop->turn(100ms);
    EXPECT_GE(Loop::Clock::now() - before, 100ms);
}

TEST_F(WindowTest, AcceptsOnlyPossibleSizes) {
    Owner owner;
    LayerWindow window(*connection, owner, {.size = {0, 30}});
    owner.window = &window;
    EXPECT_NE(window.show().error().message.find("needs a width"), std::string::npos);
    for (const Size size : {Size{-1, 30}, Size{30, 1 << 20}}) {
        EXPECT_FALSE(window.change({.size = size}));
    }
    EXPECT_FALSE(window.change({.anchors = {.left = true, .right = true}}));
    EXPECT_FALSE(window.change({.margins = {.top = INT32_MIN}, .size = {10, 10}}));
    EXPECT_FALSE(window.change({.size = {10, 10}, .reserve = -2}));
    EXPECT_TRUE(window.change({.size = {10, 10}}));
    EXPECT_TRUE(window.show());
    settle();
    EXPECT_EQ(surface().size(), (Size{10, 10}));
}

TEST_F(WindowTest, ChangesInPlaceWithoutDrawing) {
    Owner owner;
    const auto window = show(owner, bar());
    auto options = window->options();
    options.layer = Layer::overlay;
    options.margins.top = 7;
    options.reserve = 5;
    options.keyboard = KeyboardMode::on_demand;
    EXPECT_TRUE(window->change(options));
    settle();
    EXPECT_EQ(surface().layer.layer, 3U);
    EXPECT_EQ(surface().layer.top, 7);
    EXPECT_EQ(surface().layer.zone, 5);
    EXPECT_EQ(surface().layer.keyboard, 2U);
    EXPECT_EQ(owner.painted, 1);
    // The same again is not worth a message.
    const int commits = surface().commits;
    EXPECT_TRUE(window->change(options));
    settle();
    EXPECT_EQ(surface().commits, commits);
}

TEST_F(WindowTest, ResizesWithANewPicture) {
    Owner owner;
    const auto window = show(owner, bar());
    auto options = window->options();
    options.size.height = 50;
    EXPECT_TRUE(window->change(options));
    settle();
    EXPECT_EQ(window->size(), (Size{1920, 50}));
    EXPECT_EQ(surface().size(), (Size{1920, 50}));
    EXPECT_TRUE(surface().configures.empty());
    expect_picture(surface(), owner);
    EXPECT_EQ(owner.resizes, 2);
    EXPECT_EQ(owner.painted, 2);
}

TEST_F(WindowTest, RoomAroundABarDoesNotMoveIt) {
    Owner owner;
    auto options = bar();
    options.margins = {.top = 10, .right = 10, .bottom = 2, .left = 10};
    const auto window = show(owner, options);
    EXPECT_EQ(surface().input, std::nullopt);
    // A picture that does not belong to the size would be seen in the wrong place.
    int commits = 0;
    surface().on_commit = [&] {
        ++commits;
        EXPECT_EQ(surface().size().height, surface().layer.size.height);
        EXPECT_EQ(surface().size().width, 1920 - surface().layer.left - surface().layer.right);
        // Without room there is no need to say where the content is.
        const auto content =
            surface().input ? surface().input->at(0) : Area{0, 0, surface().size().width, 30};
        EXPECT_EQ(content.x + surface().layer.left, 10);
        EXPECT_EQ(content.y + surface().layer.top, 10);
        EXPECT_EQ(content.width, 1900);
        EXPECT_EQ(content.height, 30);
        EXPECT_EQ(surface().layer.zone + surface().layer.top, 40);
    };
    for (const int room : {4, 20, 0}) {
        SCOPED_TRACE(room);
        options.around = {room, room, room, room};
        EXPECT_TRUE(window->change(options));
        settle();
        const int inside = std::min(room, 10); // the rest would be outside of the monitor
        EXPECT_EQ(window->around(), (Margins{inside, inside, room, inside}));
        EXPECT_EQ(window->size(), (Size{1900 + 2 * inside, 30 + inside + room}));
        expect_picture(surface(), owner);
    }
    EXPECT_GE(commits, 3);
    surface().on_commit = {};
    options.around = {.top = -1};
    EXPECT_FALSE(window->change(options));
}

TEST_F(WindowTest, OnlyTheLastOfManySizesIsDrawn) {
    Owner owner;
    const auto window = show(owner, bar());
    for (int width = 100; width <= 200; ++width) {
        surface().configure({width, 30});
    }
    settle();
    EXPECT_EQ(window->size(), (Size{200, 30}));
    EXPECT_TRUE(surface().configures.empty());
    EXPECT_LE(owner.painted, 4);
    expect_picture(surface(), owner);
}

TEST_F(WindowTest, ResizesEvenIfTheMonitorIsOff) {
    Owner owner;
    const auto window = show(owner, bar());
    compositor->hold_frames = true;
    owner.draw({0, 0, 10, 10}, 0xffff0000);
    settle();
    EXPECT_EQ(owner.painted, 2);
    // No more frames until the monitor is ready again,
    owner.draw({0, 0, 10, 10}, 0xff00ff00);
    settle();
    EXPECT_EQ(owner.painted, 2);
    // but a new size cannot wait.
    surface().configure({640, 30});
    settle();
    EXPECT_EQ(owner.painted, 3);
    EXPECT_EQ(surface().size(), (Size{640, 30}));
    compositor->finish_frames();
    settle();
    EXPECT_EQ(owner.painted, 3);
}

TEST_F(WindowTest, SameSizeConfiguresAreOnlyConfirmed) {
    Owner owner;
    const auto window = show(owner, bar());
    surface().configure({1920, 30});
    settle();
    EXPECT_TRUE(surface().configures.empty());
    EXPECT_EQ(owner.painted, 1);
    EXPECT_EQ(owner.resizes, 1);
}

TEST_F(WindowTest, TheCompositorMayCloseItAtAnyTime) {
    Owner owner;
    auto window = show(owner, bar());
    surface().close();
    settle();
    EXPECT_EQ(owner.closes, 1);
    EXPECT_FALSE(window->visible());
    EXPECT_EQ(compositor->surfaces.size(), 0U);
    // It can come back, from inside the call as well.
    owner.on_closed = [&] { EXPECT_TRUE(window->show()); };
    EXPECT_TRUE(window->show());
    settle();
    surface().close();
    settle();
    EXPECT_TRUE(surface().mapped);
    expect_picture(surface(), owner);
    // Or go for good.
    owner.on_closed = [&] { window.reset(); };
    surface().close();
    settle();
    EXPECT_EQ(window, nullptr);
    EXPECT_EQ(owner.closes, 3);
}

TEST_F(WindowTest, ClosesBeforeItWasEverVisible) {
    Owner owner;
    LayerWindow window(*connection, owner, bar());
    owner.window = &window;
    EXPECT_TRUE(window.show());
    until([&] { return compositor->window_count() == 1; });
    surface().close();
    surface().configure({100, 100});
    settle();
    EXPECT_EQ(owner.closes, 1);
    EXPECT_EQ(owner.painted, 0);
}

TEST_F(WindowTest, HidingFreesEverything) {
    Owner owner;
    const auto window = show(owner, bar());
    window->set_blur_area({{0, 0, 10, 10}});
    settle();
    window->hide();
    window->hide();
    EXPECT_EQ(window->surface(), nullptr);
    EXPECT_TRUE(window->size().empty());
    settle();
    EXPECT_EQ(compositor->surfaces.size(), 0U);
    EXPECT_EQ(owner.closes, 0);
    EXPECT_TRUE(window->show());
    settle();
    expect_picture(surface(), owner);
    EXPECT_EQ(surface().blur.size(), 1U);
    // Hidden again before the compositor could answer.
    window->hide();
    EXPECT_TRUE(window->show());
    window->hide();
    settle();
    EXPECT_EQ(compositor->surfaces.size(), 0U);
}

// niri gives the keyboard to a window that wants it on demand when it appears.
TEST_F(WindowTest, WantsTheKeyboardOnDemandOnlyAfterItAppeared) {
    Owner owner;
    auto options = bar();
    options.keyboard = KeyboardMode::on_demand;
    const auto window = show(owner, options);
    EXPECT_TRUE(surface().mapped);
    EXPECT_EQ(surface().keyboard_when_mapped, 0U);
    EXPECT_EQ(surface().layer.keyboard, 2U);
    window->hide();
    EXPECT_TRUE(window->show());
    settle();
    EXPECT_EQ(surface().keyboard_when_mapped, 0U);
    EXPECT_EQ(surface().layer.keyboard, 2U);
    // Always is always.
    options.keyboard = KeyboardMode::exclusive;
    EXPECT_TRUE(window->change(options));
    window->hide();
    EXPECT_TRUE(window->show());
    settle();
    EXPECT_EQ(surface().keyboard_when_mapped, 1U);
}

TEST_F(WindowTest, OldLayerShellsGetNoOnDemandKeyboard) {
    start({.versions = {{"zwlr_layer_shell_v1", 1}}});
    Owner owner;
    auto options = bar();
    options.keyboard = KeyboardMode::on_demand;
    const auto window = show(owner, options);
    EXPECT_EQ(surface().layer.keyboard, 0U);
    options.layer = Layer::overlay; // not possible there, and not a mistake
    EXPECT_TRUE(window->change(options));
}

// Monitors that come and go

TEST_F(WindowTest, ItsMonitorIsUnplugged) {
    for (const bool close_first : {true, false}) {
        auto &output = compositor->add_output({.compositor = *compositor, .name = "TEST-2"});
        settle();
        std::vector<std::string> order;
        Owner owner(&order);
        auto options = bar();
        options.monitor = "TEST-2";
        const auto window = show(owner, options);
        EXPECT_EQ(surface().output, &output);
        order.clear();
        const auto listener = connection->on_monitor_removed.listen([&](const Monitor &monitor) {
            order.push_back("removed " + monitor.name);
            EXPECT_FALSE(window->visible());
        });
        compositor->remove_output(output, close_first);
        settle();
        EXPECT_EQ(order, (std::vector<std::string>{"closed", "removed TEST-2"}));
        EXPECT_EQ(window->show().error().message, "There is no monitor called TEST-2");
        // Plugged in again, it has the same name.
        const auto added = connection->on_monitor_added.listen(
            [&](const Monitor &) { EXPECT_TRUE(window->show()); });
        auto &again = compositor->add_output({.compositor = *compositor, .name = "TEST-2"});
        settle();
        EXPECT_TRUE(surface().mapped);
        EXPECT_EQ(surface().output, &again);
        compositor->remove_output(again);
        settle();
    }
}

TEST_F(WindowTest, TheMonitorVanishesWhileTheWindowOpens) {
    auto &output = compositor->add_output({.compositor = *compositor, .name = "TEST-2"});
    settle();
    Owner owner;
    auto options = bar();
    options.monitor = "TEST-2";
    LayerWindow window(*connection, owner, options);
    owner.window = &window;
    // The client does not know yet that it is gone.
    compositor->remove_output(output);
    EXPECT_TRUE(window.show());
    settle();
    EXPECT_FALSE(window.visible());
    EXPECT_EQ(owner.closes, 1);
    EXPECT_FALSE(lost);
}

TEST_F(WindowTest, TheMonitorVanishesDuringAFrame) {
    auto &output = compositor->add_output({.compositor = *compositor, .name = "TEST-2"});
    settle();
    Owner owner;
    auto options = bar();
    options.monitor = "TEST-2";
    const auto window = show(owner, options);
    compositor->hold_frames = true;
    owner.draw({0, 0, 5, 5}, 0xffffffff);
    owner.on_paint = [&] { compositor->remove_output(output); };
    until([&] { return owner.painted == 2; });
    owner.on_paint = nullptr;
    window->request_frame();
    settle();
    EXPECT_EQ(owner.closes, 1);
    EXPECT_FALSE(lost);
}

// Frames and buffers

TEST_F(WindowTest, SendsExactlyWhatChanged) {
    Owner owner;
    const auto window = show(owner, bar());
    owner.draw({10, 5, 20, 10}, 0xffff0000);
    settle();
    EXPECT_EQ(surface().damage, (std::vector<Area>{{10, 5, 20, 10}}));
    owner.draw({100, 5, 20, 10}, 0xff00ff00);
    owner.draw({300, 5, 1, 1}, 0xff0000ff);
    settle();
    EXPECT_EQ(surface().damage, (std::vector<Area>{{100, 5, 20, 10}, {300, 5, 1, 1}}));
    EXPECT_EQ(owner.painted, 3);
    expect_picture(surface(), owner);
}

// The compositor keeps the picture it builds from the damage alone, so any mistake
// in which buffer holds what shows up as a difference.
TEST_F(WindowTest, ManyRandomFramesAlwaysMatch) {
    std::mt19937 random(7);
    const auto number = [&](int from, int to) {
        return std::uniform_int_distribution(from, to)(random);
    };
    for (const auto release : {Release::at_once, Release::when_replaced}) {
        compositor->release = release;
        Owner owner;
        const auto window = show(owner, {.size = {60, 40}});
        for (int round = 0; round < 600; ++round) {
            if (number(0, 40) == 0) {
                EXPECT_TRUE(window->change({.size = {number(30, 90), number(20, 60)}}));
                settle();
            }
            if (number(0, 60) == 0) {
                surface().set_scale(static_cast<std::uint32_t>(number(100, 300)));
                settle();
            }
            const Size size = window->pixel_size();
            for (int i = number(1, 12); i > 0; --i) {
                const int x = number(0, size.width - 1), y = number(0, size.height - 1);
                owner.draw({x, y, number(1, size.width - x), number(1, size.height - y)},
                           0xff000000U | static_cast<std::uint32_t>(random() & 0xffffff));
            }
            if (number(0, 5) > 0) {
                settle();
                ASSERT_EQ(surface().pixels, owner.size);
                ASSERT_TRUE(surface().content == owner.picture) << "round " << round;
                ASSERT_TRUE(compositor->faults.empty()) << compositor->faults[0];
            }
        }
        EXPECT_GT(owner.painted, 300);
    }
}

TEST_F(WindowTest, DrawsAtMostOncePerRefresh) {
    Owner owner;
    const auto window = show(owner, bar());
    compositor->hold_frames = true;
    owner.draw({0, 0, 1, 1}, 0xff000001);
    settle();
    ASSERT_EQ(owner.painted, 2);
    for (int i = 0; i < 5; ++i) {
        owner.draw({i, 0, 1, 1}, 0xff000002);
        settle();
    }
    EXPECT_EQ(owner.painted, 2);
    compositor->finish_frames();
    settle();
    EXPECT_EQ(owner.painted, 3);
    expect_picture(surface(), owner);
    compositor->finish_frames();
    settle();
    EXPECT_EQ(owner.painted, 3);
    EXPECT_TRUE(surface().frames.empty());
}

TEST_F(WindowTest, AnimationsThatChangeNothingStillWaitForTheMonitor) {
    Owner owner;
    const auto window = show(owner, bar());
    compositor->hold_frames = true;
    owner.on_prepare = [&] { window->request_frame(); };
    window->request_frame();
    settle();
    const int prepared = owner.prepared;
    settle();
    EXPECT_EQ(owner.prepared, prepared) << "it draws without waiting";
    compositor->finish_frames();
    settle();
    EXPECT_EQ(owner.prepared, prepared + 1);
    EXPECT_EQ(owner.painted, 1);
    owner.on_prepare = nullptr;
}

TEST_F(WindowTest, WaitsUntilABufferIsFree) {
    compositor->release = Release::never;
    Owner owner;
    const auto window = show(owner, bar());
    std::vector<wl_resource *> held{surface().buffer};
    owner.draw({0, 0, 1, 1}, 0xff000001);
    settle();
    held.push_back(surface().buffer);
    EXPECT_NE(held[0], held[1]);
    owner.draw({1, 0, 1, 1}, 0xff000002);
    settle();
    EXPECT_EQ(owner.painted, 2) << "there should be no third buffer";
    loop->turn(0ms);
    const auto before = Loop::Clock::now();
    loop->turn(50ms);
    EXPECT_GE(Loop::Clock::now() - before, 50ms);
    wl_buffer_send_release(held[0]);
    settle();
    EXPECT_EQ(owner.painted, 3);
    expect_picture(surface(), owner);
}

TEST_F(WindowTest, HiddenWhileItWaitsForABuffer) {
    compositor->release = Release::never;
    Owner owner;
    const auto window = show(owner, bar());
    owner.draw({0, 0, 1, 1}, 0xff000001);
    settle();
    owner.draw({0, 0, 1, 1}, 0xff000002);
    settle();
    window->hide();
    settle();
    EXPECT_EQ(compositor->surfaces.size(), 0U);
}

TEST_F(WindowTest, MayHideWhileItPrepares) {
    Owner owner;
    const auto window = show(owner, bar());
    owner.on_prepare = [&] { window->hide(); };
    window->request_frame();
    settle();
    EXPECT_FALSE(window->visible());
    EXPECT_EQ(owner.painted, 1);
}

TEST_F(WindowTest, MayHideAndReopenInTheMiddleOfAFrame) {
    for (const bool paints : {false, true}) {
        for (const bool reopens : {false, true}) {
            Owner owner;
            const auto window = show(owner, bar());
            auto &hook = paints ? owner.on_paint : owner.on_prepare;
            bool hidden = false;
            hook = [&] {
                if (std::exchange(hidden, true)) {
                    return;
                }
                window->hide();
                if (reopens) {
                    EXPECT_TRUE(window->show());
                }
            };
            owner.draw({0, 0, 5, 5}, 0xff00ff00);
            settle();
            EXPECT_EQ(window->visible(), reopens);
            EXPECT_EQ(compositor->window_count(), reopens ? 1U : 0U);
            if (reopens) {
                expect_picture(surface(), owner);
            }
        }
    }
}

TEST_F(WindowTest, MayBeDestroyedWhenItIsResized) {
    Owner owner;
    auto window = show(owner, bar());
    struct : Owner {
        using Owner::Owner;
        void resized() override { target->reset(); }
        std::unique_ptr<LayerWindow> *target = nullptr;
    } other;
    auto second = std::make_unique<LayerWindow>(*connection, other, bar());
    other.window = second.get();
    other.target = &second;
    EXPECT_TRUE(second->show());
    settle();
    EXPECT_EQ(second, nullptr);
    // One window may also take another with it.
    second = std::make_unique<LayerWindow>(*connection, owner, bar());
    owner.on_prepare = [&] { second.reset(); };
    window->request_frame();
    EXPECT_TRUE(second->show());
    settle();
    EXPECT_EQ(second, nullptr);
    owner.on_prepare = nullptr;
}

TEST_F(WindowTest, SolidWindowsNeedNoPixels) {
    Owner owner;
    owner.changes.solid = 0x80400000;
    const auto window = show(owner, bar());
    EXPECT_EQ(owner.painted, 0);
    EXPECT_EQ(surface().pixels, (Size{1, 1}));
    EXPECT_EQ(surface().size(), (Size{1920, 30}));
    EXPECT_EQ(surface().pixel(0, 0), 0x80400000U);
    EXPECT_EQ(compositor->buffers, 1);
    // The same color again changes nothing.
    owner.changes.solid = 0x80400000;
    window->request_frame();
    settle();
    EXPECT_EQ(surface().painted, 1);
    owner.changes.solid = 0xff123456;
    window->request_frame();
    settle();
    EXPECT_EQ(surface().pixel(0, 0), 0xff123456U);
    // Then a real picture, and back.
    owner.draw({0, 0, 1, 1}, 0xffffffff);
    settle();
    EXPECT_EQ(owner.painted, 1);
    expect_picture(surface(), owner);
    owner.changes.solid = 0xff000000;
    window->request_frame();
    settle();
    EXPECT_EQ(surface().pixels, (Size{1, 1}));
}

TEST_F(WindowTest, SolidWindowsWorkOnEveryCompositor) {
    for (const auto &without :
         {std::vector<std::string>{"wp_single_pixel_buffer_manager_v1"},
          std::vector<std::string>{"wp_single_pixel_buffer_manager_v1", "wp_viewporter"}}) {
        start({.without = without});
        Owner owner;
        owner.changes.solid = 0xff102030;
        const auto window = show(owner, bar());
        EXPECT_EQ(owner.painted, 0);
        EXPECT_EQ(surface().pixel(0, 0), 0xff102030U);
        EXPECT_EQ(surface().size(), (Size{1920, 30}));
        window->hide();
        settle();
    }
}

// Another kind of buffer in place of shared memory.
class CountingBuffers final : public Buffers {
  public:
    explicit CountingBuffers(Connection &connection, std::string &log)
        : inner_(shared_memory_buffers(connection)), log_(log) {}
    ~CountingBuffers() override { log_ += "destroy "; }
    bool ready(Size size) override { return !blocked && inner_->ready(size); }
    Result<void> begin(Frame &frame) override {
        if (fail) {
            return failure("no memory");
        }
        log_ += "begin ";
        inner_->available = available;
        return inner_->begin(frame);
    }
    void commit(wl_surface *surface, const Damage &changed) override {
        log_ += "commit ";
        inner_->commit(surface, changed);
        if (lose) {
            lost();
        }
    }
    bool has_spare() const noexcept override { return false; }
    void trim() noexcept override {}
    void clear() noexcept override {
        log_ += "clear ";
        inner_->clear();
    }
    bool fail = false;
    bool blocked = false; // like a GPU that is still busy
    bool lose = false;    // like a GPU that breaks

  private:
    std::unique_ptr<Buffers> inner_;
    std::string &log_;
};

TEST_F(WindowTest, BuffersCanBeReplaced) {
    Owner owner;
    std::string log;
    const auto window = show(owner, bar());
    auto mine = std::make_unique<CountingBuffers>(*connection, log);
    auto *buffers = mine.get();
    window->set_buffers(std::move(mine));
    settle();
    EXPECT_EQ(log, "begin commit ");
    EXPECT_EQ(owner.painted, 2);
    // A failure is reported, and the next frame paints everything.
    buffers->fail = true;
    owner.draw({0, 0, 1, 1}, 0xffffffff);
    settle();
    expected_problems = {"no memory"};
    buffers->fail = false;
    owner.draw({5, 0, 1, 1}, 0xffffffff);
    until([&] { return owner.painted == 3; });
    settle();
    EXPECT_TRUE(owner.repainted.contains({0, 0, 1920, 30}));
    expect_picture(surface(), owner);
    window->set_buffers(nullptr);
    settle();
    EXPECT_EQ(log, "begin commit begin commit destroy ");
    expect_picture(surface(), owner);
}

TEST_F(WindowTest, PaintsEverythingAgainWhenThePictureIsLost) {
    Owner owner;
    std::string log;
    const auto window = show(owner, bar());
    auto mine = std::make_unique<CountingBuffers>(*connection, log);
    auto *buffers = mine.get();
    window->set_buffers(std::move(mine));
    settle();
    const int before = owner.painted;
    // Nobody has to ask for a frame.
    buffers->lost();
    settle();
    EXPECT_EQ(owner.painted, before + 1);
    EXPECT_TRUE(owner.repainted.contains({0, 0, 1920, 30}));
    // The same if it turns out while the picture is on its way.
    buffers->lose = true;
    owner.draw({0, 0, 1, 1}, 0xffffffff);
    until([&] { return owner.painted == before + 2; });
    EXPECT_TRUE(owner.repainted.contains({0, 0, 1, 1}));
    EXPECT_FALSE(owner.repainted.contains({0, 0, 1920, 30}));
    buffers->lose = false;
    settle();
    EXPECT_EQ(owner.painted, before + 3);
    EXPECT_TRUE(owner.repainted.contains({0, 0, 1920, 30}));
    // It does not wait for the next try after a failure either.
    buffers->fail = true;
    owner.draw({0, 0, 1, 1}, 0xff000000);
    settle();
    expected_problems = {"no memory"};
    buffers->fail = false;
    buffers->lost();
    settle();
    EXPECT_EQ(owner.painted, before + 4);
    window->hide();
    settle();
    EXPECT_EQ(owner.painted, before + 4);
}

// An animation asks for the next frame whether or not this one can be painted.
TEST_F(WindowTest, WaitsBeforeItTriesAgainWithoutBuffers) {
    Owner owner;
    std::string log;
    const auto window = show(owner, bar());
    auto mine = std::make_unique<CountingBuffers>(*connection, log);
    auto *buffers = mine.get();
    window->set_buffers(std::move(mine));
    settle();
    buffers->fail = true;
    std::vector<Loop::Clock::time_point> tries;
    owner.on_prepare = [&] {
        tries.push_back(Loop::Clock::now());
        window->request_frame();
    };
    owner.draw({0, 0, 1, 1}, 0xff000001);
    until([&] { return tries.size() == 3; });
    EXPECT_GE(tries[1] - tries[0], 1s);
    EXPECT_GE(tries[2] - tries[1], 1s);
    settle();
    EXPECT_EQ(tries.size(), 3U);
    EXPECT_EQ(problems, (std::vector<std::string>{"no memory"})) << "once is enough";
    // By itself it goes on when it can. Other buffers are tried at once.
    owner.on_prepare = nullptr;
    buffers->fail = false;
    until([&] { return owner.painted == 3; });
    settle();
    expect_picture(surface(), owner);
    buffers->fail = true;
    owner.draw({0, 0, 1, 1}, 0xff000002);
    settle();
    EXPECT_EQ(owner.painted, 3);
    window->set_buffers(nullptr);
    settle();
    EXPECT_EQ(owner.painted, 4);
    expect_picture(surface(), owner);
    expected_problems = {"no memory", "no memory"};
}

TEST_F(WindowTest, BuffersCanBeReplacedWhileAFrameWaitsForThem) {
    for (const bool shared : {false, true}) {
        compositor->release = shared ? Release::never : Release::when_replaced;
        Owner owner;
        std::string log;
        const auto window = show(owner, bar());
        if (!shared) {
            auto mine = std::make_unique<CountingBuffers>(*connection, log);
            mine->blocked = true;
            window->set_buffers(std::move(mine));
        }
        owner.draw({0, 0, 1, 1}, 0xff000001);
        settle();
        owner.draw({0, 0, 1, 1}, 0xff000002);
        settle();
        const int painted = owner.painted;
        EXPECT_EQ(painted, shared ? 2 : 1) << "it does not wait";
        window->set_buffers(nullptr);
        settle();
        EXPECT_EQ(owner.painted, painted + 1);
        expect_picture(surface(), owner);
        compositor->release = Release::when_replaced;
    }
}

TEST_F(WindowTest, ANewSizeIsConfirmedTogetherWithItsPicture) {
    Owner owner;
    std::string log;
    const auto window = show(owner, bar());
    auto mine = std::make_unique<CountingBuffers>(*connection, log);
    auto *buffers = mine.get();
    window->set_buffers(std::move(mine));
    settle();
    const int confirmed = surface().acknowledgements;
    buffers->blocked = true;
    surface().configure({640, 30});
    settle();
    // Something else is sent in the meantime.
    window->set_opaque_area({{0, 0, 5, 5}});
    settle();
    EXPECT_EQ(surface().opaque.size(), 1U);
    EXPECT_EQ(surface().acknowledgements, confirmed);
    EXPECT_EQ(surface().size(), (Size{1920, 30}));
    buffers->blocked = false;
    buffers->available();
    settle();
    EXPECT_EQ(surface().acknowledgements, confirmed + 1);
    EXPECT_EQ(surface().size(), (Size{640, 30}));
    expect_picture(surface(), owner);
}

// As when the GPU is lost while it draws.
TEST_F(WindowTest, BuffersCanBeReplacedInTheMiddleOfAFrame) {
    Owner owner;
    const auto window = show(owner, bar());
    bool replaced = false;
    owner.on_paint = [&] {
        if (!std::exchange(replaced, true)) {
            window->set_buffers(nullptr);
        }
    };
    owner.draw({0, 0, 5, 5}, 0xff00ff00);
    settle();
    EXPECT_EQ(owner.painted, 3);
    expect_picture(surface(), owner);
}

// Memory shared with the compositor, in KiB.
std::size_t shared_kib() {
    std::size_t total = 0;
    auto *file = std::fopen("/proc/self/smaps", "r");
    if (file == nullptr) {
        ADD_FAILURE() << "cannot read the memory map";
        return 0;
    }
    std::array<char, 512> line;
    bool ours = false;
    while (std::fgets(line.data(), line.size(), file) != nullptr) {
        const std::string_view text = line.data();
        std::size_t kib = 0;
        if (text.find("memfd:minnow-window") != std::string_view::npos) {
            ours = true;
        } else if (ours && std::sscanf(line.data(), "Size: %zu", &kib) == 1) {
            total += kib;
            ours = false;
        }
    }
    std::fclose(file);
    return total;
}

TEST_F(WindowTest, KeepsOneBufferWhenItIsQuiet) {
    // The compositor in this process maps each buffer as well.
    constexpr std::size_t one = 2 * 1920 * 30 * 4 / 1024;
    EXPECT_EQ(shared_kib(), 0U);
    Owner owner;
    const auto window = show(owner, bar());
    EXPECT_NEAR(static_cast<double>(shared_kib()), one, 16);
    const auto started = Loop::Clock::now();
    owner.draw({0, 0, 10, 10}, 0xffffffff);
    settle();
    EXPECT_NEAR(static_cast<double>(shared_kib()), 2 * one, 16);
    until([&] { return shared_kib() < 2 * one - 32; });
    EXPECT_GE(Loop::Clock::now() - started, 5s);
    settle();
    EXPECT_NEAR(static_cast<double>(shared_kib()), one, 16);
    // The picture is still there, and changes as before.
    owner.draw({50, 0, 10, 10}, 0xff00ffff);
    settle();
    EXPECT_FALSE(owner.repainted.contains({0, 0, 10, 10}));
    expect_picture(surface(), owner);
    window->hide();
    settle();
    EXPECT_EQ(shared_kib(), 0U);
}

TEST_F(WindowTest, OneBufferIsEnoughIfTheCompositorCopies) {
    compositor->release = Release::at_once;
    Owner owner;
    const auto window = show(owner, bar());
    for (int i = 0; i < 10; ++i) {
        owner.draw({i, 0, 1, 1}, 0xffffffff);
        settle();
    }
    EXPECT_NEAR(static_cast<double>(shared_kib()), 2 * 1920 * 30 * 4 / 1024, 16);
}

// Scale

TEST_F(WindowTest, DrawsInRealPixels) {
    compositor->outputs[0]->scale = 180;
    connect();
    Owner owner;
    const auto window = show(owner, bar(31));
    EXPECT_DOUBLE_EQ(window->scale(), 1.5);
    EXPECT_EQ(window->size(), (Size{1280, 31}));
    EXPECT_EQ(window->pixel_size(), (Size{1920, 47})); // 46.5, rounded up
    EXPECT_EQ(surface().pixels, (Size{1920, 47}));
    EXPECT_EQ(surface().size(), (Size{1280, 31}));
    EXPECT_EQ(owner.painted, 1) << "it was drawn in the wrong scale first";

    surface().set_scale(240);
    settle();
    EXPECT_EQ(surface().pixels, (Size{2560, 62}));
    EXPECT_EQ(surface().size(), (Size{1280, 31}));
    EXPECT_EQ(owner.resizes, 2);
    surface().set_scale(240);
    surface().set_scale(0);
    settle();
    EXPECT_EQ(owner.painted, 2);
    expect_picture(surface(), owner);
}

TEST_F(WindowTest, UsesWholeScalesOnOlderCompositors) {
    struct Case {
        test::Compositor::Options options;
        Size pixels;
    };
    const Case cases[] = {
        // Told by the compositor
        {{.without = {"wp_fractional_scale_manager_v1", "wp_viewporter"}}, {2560, 60}},
        // Guessed from the monitor
        {{.without = {"wp_fractional_scale_manager_v1", "wp_viewporter"},
          .versions = {{"wl_compositor", 5}}},
         {2560, 60}},
        // Guessed, and exact because there is a viewport
        {{.without = {"wp_fractional_scale_manager_v1"}, .versions = {{"wl_compositor", 5}}},
         {1920, 45}},
    };
    for (const auto &[options, pixels] : cases) {
        start(options);
        compositor->outputs[0]->scale = 180;
        connect();
        Owner owner;
        const auto window = show(owner, bar());
        EXPECT_EQ(surface().pixels, pixels);
        EXPECT_EQ(surface().size(), (Size{1280, 30}));
        expect_picture(surface(), owner);
        window->hide();
        settle();
    }
}

TEST_F(WindowTest, FollowsTheScaleOfItsMonitorOnOlderCompositors) {
    for (const bool viewports : {false, true}) {
        std::vector<std::string> without{"wp_fractional_scale_manager_v1"};
        if (!viewports) {
            without.emplace_back("wp_viewporter");
        }
        start({.without = without, .versions = {{"wl_compositor", 5}}});
        Owner owner;
        auto options = bar();
        options.monitor = "TEST-1";
        const auto window = show(owner, options);
        EXPECT_EQ(surface().pixels, (Size{1920, 30}));
        auto &output = *compositor->outputs[0];
        output.scale = 180;
        output.send();
        surface().configure({1280, 30});
        settle();
        EXPECT_DOUBLE_EQ(window->scale(), viewports ? 1.5 : 2);
        EXPECT_EQ(surface().pixels, viewports ? (Size{1920, 45}) : (Size{2560, 60}));
        EXPECT_EQ(surface().size(), (Size{1280, 30}));
        expect_picture(surface(), owner);
        window->hide();
        settle();
    }
}

TEST_F(WindowTest, SurvivesAnAbsurdScale) {
    Owner owner;
    const auto window = show(owner, {.size = {10, 10}});
    surface().set_scale(0xffffffff);
    settle();
    EXPECT_EQ(window->pixel_size(), (Size{1000, 1000}));
    surface().set_scale(1);
    settle();
    EXPECT_EQ(window->pixel_size(), (Size{1, 1}));
    expect_picture(surface(), owner);
}

// Areas

TEST_F(WindowTest, SendsItsAreas) {
    Owner owner;
    const auto window = show(owner, bar());
    EXPECT_FALSE(surface().input);
    window->set_input_area(std::vector<Area>{});
    window->set_opaque_area({{0, 0, 1920, 20}});
    window->set_blur_area({{0, 0, 10, 30}, {20, 0, 10, 30}});
    settle();
    ASSERT_TRUE(surface().input);
    EXPECT_TRUE(surface().input->empty());
    EXPECT_EQ(surface().opaque, (std::vector<Area>{{0, 0, 1920, 20}}));
    EXPECT_EQ(surface().blur, (std::vector<Area>{{0, 0, 10, 30}, {20, 0, 10, 30}}));
    EXPECT_EQ(owner.painted, 1);
    const int commits = surface().commits;
    window->set_opaque_area({{0, 0, 1920, 20}});
    settle();
    EXPECT_EQ(surface().commits, commits);
    window->set_input_area(std::nullopt);
    window->set_blur_area({});
    settle();
    EXPECT_FALSE(surface().input);
    EXPECT_TRUE(surface().blur.empty());
}

// Popups

TEST_F(WindowTest, AMenuOpensNextToItsButton) {
    Owner owner, menu_owner;
    const auto window = show(owner, bar());
    auto options = menu();
    options.offset_y = 4;
    options.grab = UserAction{.seat = connection->globals().back().name, .serial = 1};
    const auto menu = popup(*window, menu_owner, options);
    settle();
    ASSERT_EQ(compositor->window_count(), 2U);
    EXPECT_EQ(surface(1).parent, &surface(0));
    EXPECT_TRUE(surface(1).mapped);
    EXPECT_EQ(surface(1).size(), (Size{100, 80}));
    EXPECT_EQ(menu->x(), 175);
    EXPECT_EQ(menu->y(), 34);
    expect_picture(surface(1), menu_owner);

    options.size = {120, 90};
    options.anchor.x = 300;
    EXPECT_TRUE(menu->change(options));
    settle();
    EXPECT_EQ(surface(1).size(), (Size{120, 90}));
    EXPECT_EQ(menu->x(), 265);
    EXPECT_TRUE(surface(1).configures.empty());
    // Only moved: nothing to draw.
    options.anchor.x = 400;
    EXPECT_TRUE(menu->change(options));
    settle();
    EXPECT_EQ(menu->x(), 365);
    EXPECT_EQ(menu_owner.painted, 2);
    EXPECT_TRUE(surface(1).configures.empty());
}

TEST_F(WindowTest, RoomAroundAMenuDoesNotMoveIt) {
    Owner owner, menu_owner;
    const auto window = show(owner, bar());
    auto options = menu();
    const auto menu = popup(*window, menu_owner, options);
    settle();
    const auto place = surface(1).positioner.place();
    EXPECT_EQ(surface(1).geometry, std::nullopt);
    surface(1).on_commit = [&] {
        const auto [x, y, width, height] = surface(1).geometry.value();
        EXPECT_EQ(surface(1).size(), (Size{width + 2 * x, height + 2 * y}));
        EXPECT_EQ((Size{width, height}), options.size);
    };
    for (const int room : {5, 30, 0}) {
        SCOPED_TRACE(room);
        options.around = {room, room, room, room};
        EXPECT_TRUE(menu->change(options));
        settle();
        EXPECT_EQ(surface(1).geometry->x, room);
        EXPECT_EQ(surface(1).positioner.place(), place);
        expect_picture(surface(1), menu_owner);
    }
    surface(1).on_commit = {};
    options.size = {50, 60};
    options.around = {.top = 7};
    EXPECT_TRUE(menu->change(options));
    settle();
    EXPECT_EQ(surface(1).size(), (Size{50, 67}));
    EXPECT_EQ(surface(1).geometry, (Area{0, 7, 50, 60}));
    options.around = {.left = 1 << 20};
    EXPECT_FALSE(menu->change(options));
}

TEST_F(WindowTest, PopupsMoveTogetherWithTheContent) {
    Owner owner, menu_owner;
    auto options = bar();
    options.margins = {.top = 20, .left = 20};
    const auto window = show(owner, options);
    EXPECT_FALSE(window->move_popups_first(options));
    auto larger = options;
    larger.around = {.top = 7, .left = 9};
    EXPECT_FALSE(window->move_popups_first(larger)) << "there are none";
    const auto menu = popup(*window, menu_owner, this->menu());
    settle();
    const auto before = surface(1).place;

    // The window changes its mind.
    EXPECT_TRUE(window->move_popups_first(larger));
    settle();
    EXPECT_EQ(surface(1).place, before) << "it waits for the window";
    EXPECT_FALSE(window->move_popups_first(options));
    settle();
    EXPECT_EQ(surface(1).place, before);
    EXPECT_TRUE(surface(1).configures.empty());

    EXPECT_TRUE(window->move_popups_first(larger));
    settle();
    EXPECT_FALSE(window->move_popups_first(larger)) << "it has been asked already";
    EXPECT_TRUE(window->change(larger));
    settle();
    EXPECT_EQ(surface(1).place, (Area{before.x + 9, before.y + 7, before.width, before.height}));

    // Another change than the one it is prepared for.
    auto other = larger;
    other.around.top = 12;
    EXPECT_TRUE(window->move_popups_first(other));
    other.around.top = 10;
    EXPECT_TRUE(window->change(other));
    settle();
    EXPECT_EQ(surface(1).place, (Area{before.x + 9, before.y + 10, before.width, before.height}));
    EXPECT_TRUE(surface(1).configures.empty());
}

TEST_F(WindowTest, OldShellsReopenAPopupThatMoves) {
    start({.versions = {{"xdg_wm_base", 2}}});
    Owner owner, menu_owner;
    const auto window = show(owner, bar());
    const auto menu = popup(*window, menu_owner, this->menu());
    settle();
    EXPECT_TRUE(menu->change(this->menu({50, 50})));
    settle();
    EXPECT_EQ(surface(1).size(), (Size{50, 50}));
    EXPECT_EQ(menu_owner.closes, 0);
}

TEST_F(WindowTest, TheCompositorDismissesAMenu) {
    Owner owner, menu_owner, submenu_owner;
    const auto window = show(owner, bar());
    const auto menu = popup(*window, menu_owner, this->menu());
    const auto submenu = popup(*menu, submenu_owner, this->menu({40, 40}));
    settle();
    ASSERT_EQ(compositor->window_count(), 3U);
    surface(1).close();
    settle();
    EXPECT_EQ(menu_owner.closes, 1);
    EXPECT_EQ(submenu_owner.closes, 1);
    EXPECT_EQ(compositor->window_count(), 1U);
}

TEST_F(WindowTest, PopupsCloseWithTheirParentInTheRightOrder) {
    std::vector<std::string> order;
    Owner owner, first(&order), second(&order), third(&order);
    auto window = show(owner, bar());
    auto a = popup(*window, first, menu());
    auto b = popup(*a, second, menu());
    auto c = popup(*b, third, menu());
    settle();
    EXPECT_EQ(compositor->window_count(), 4U);
    window->hide();
    EXPECT_FALSE(c->visible());
    EXPECT_EQ(third.closes, 0) << "owners hear of it from the loop";
    settle();
    EXPECT_EQ(first.closes + second.closes + third.closes, 3);
    EXPECT_NE(a->show().error().message.find("parent window"), std::string::npos);
    // The parent may be gone for good.
    window.reset();
    EXPECT_FALSE(a->show());
    a.reset();
    EXPECT_FALSE(b->show());
}

TEST_F(WindowTest, TheNewestPopupOfAWindowClosesFirst) {
    std::vector<std::string> order;
    Owner owner, first, second;
    first.on_closed = [&] { order.emplace_back("first"); };
    second.on_closed = [&] { order.emplace_back("second"); };
    const auto window = show(owner, bar());
    const auto a = popup(*window, first, menu());
    const auto b = popup(*window, second, menu());
    settle();
    window->hide();
    settle();
    EXPECT_EQ(order, (std::vector<std::string>{"second", "first"}));
}

TEST_F(WindowTest, AnOwnerMayDestroyThePopupWhenItCloses) {
    Owner owner, menu_owner;
    auto window = show(owner, bar());
    auto menu = popup(*window, menu_owner, this->menu());
    settle();
    menu_owner.on_closed = [&] {
        menu.reset();
        window.reset();
    };
    surface(1).close();
    settle();
    EXPECT_EQ(menu, nullptr);
    EXPECT_EQ(compositor->surfaces.size(), 0U);
}

TEST_F(WindowTest, APopupWaitsForItsParent) {
    Owner owner, menu_owner;
    LayerWindow window(*connection, owner, bar());
    owner.window = &window;
    Popup menu(window, menu_owner, this->menu());
    menu_owner.window = &menu;
    EXPECT_FALSE(menu.show());
    EXPECT_TRUE(window.show());
    EXPECT_TRUE(menu.show());
    settle();
    ASSERT_EQ(compositor->window_count(), 2U);
    EXPECT_TRUE(surface(1).mapped);
    // The compositor reports a popup that was too early as a fault.
}

TEST_F(WindowTest, PopupsAcceptOnlyPossibleSizes) {
    Owner owner, menu_owner;
    const auto window = show(owner, bar());
    Popup menu(*window, menu_owner, {.size = {0, 10}});
    menu_owner.window = &menu;
    EXPECT_FALSE(menu.show());
    EXPECT_FALSE(menu.change({.size = {10, 1 << 20}}));
    // An anchor outside of the parent moves inside.
    EXPECT_TRUE(menu.change({.size = {10, 10}, .anchor = {5000, -50, 0, INT32_MAX}}));
    EXPECT_TRUE(menu.show());
    settle();
    EXPECT_EQ(surface(1).positioner.anchor_rect, (Area{1919, 0, 1, 30}));
}

// Normal windows

TEST_F(WindowTest, NormalWindowsHaveATitleAndASize) {
    Owner owner;
    Toplevel window(*connection, owner,
                    {.title = "Settings", .app_id = "minnow-settings", .size = {400, 300}});
    owner.window = &window;
    EXPECT_TRUE(window.show());
    settle();
    EXPECT_EQ(surface().title, "Settings");
    EXPECT_EQ(surface().app_id, "minnow-settings");
    EXPECT_TRUE(surface().server_decoration);
    EXPECT_EQ(surface().size(), (Size{400, 300}));
    EXPECT_TRUE(window.active());
    surface().configure({500, 350});
    settle();
    EXPECT_EQ(surface().size(), (Size{500, 350}));
    // The user is done with resizing, and the size stays.
    surface().configure({0, 0});
    settle();
    EXPECT_EQ(surface().size(), (Size{500, 350}));
    expect_picture(surface(), owner);
    surface().close();
    settle();
    EXPECT_EQ(owner.notes.back(), "close requested");
    EXPECT_TRUE(window.visible());
}

TEST_F(WindowTest, LongTitlesAreCutBetweenCharacters) {
    Owner owner;
    std::string title;
    while (title.size() < 100000) {
        title += "ä€😀";
    }
    Toplevel window(*connection, owner, {.title = title, .size = {40, 30}});
    owner.window = &window;
    EXPECT_TRUE(window.show());
    settle();
    EXPECT_LE(surface().title.size(), 1024U);
    EXPECT_GE(surface().title.size(), 1020U);
    EXPECT_TRUE(title.starts_with(surface().title));
    EXPECT_NE(static_cast<unsigned char>(title[surface().title.size()]) & 0xc0, 0x80);
    EXPECT_FALSE(window.change({.size = {40, 30}, .smallest = {50, 50}, .largest = {40, 40}}));
    EXPECT_TRUE(window.change({.title = "Short", .size = {40, 30}}));
    settle();
    EXPECT_EQ(surface().title, "Short");
}

TEST_F(WindowTest, AnswersPings) {
    Owner owner;
    Toplevel window(*connection, owner, {.title = "Settings", .size = {40, 30}});
    owner.window = &window;
    EXPECT_TRUE(window.show());
    settle();
    xdg_wm_base_send_ping(compositor->shell, 5);
    settle();
    EXPECT_EQ(compositor->pongs, 1);
}

TEST_F(WindowTest, OpeningAndClosingLeavesNothingBehind) {
    Owner owner, menu_owner;
    LayerWindow window(*connection, owner, bar());
    owner.window = &window;
    Popup menu(window, menu_owner, this->menu());
    menu_owner.window = &menu;
    for (int i = 0; i < 300; ++i) {
        ASSERT_TRUE(window.show());
        ASSERT_TRUE(menu.show());
        if (i % 3 == 0) {
            settle();
        } else if (i % 3 == 1) {
            loop->turn(0ms);
        }
        window.hide();
        if (i % 5 == 0) {
            settle();
        }
    }
    settle();
    EXPECT_EQ(compositor->surfaces.size(), 0U);
}

} // namespace
} // namespace minnow::wayland
