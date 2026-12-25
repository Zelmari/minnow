#pragma once

#include "support/compositor.hpp"
#include "text-input-unstable-v3-server.h"
#include "wayland/connection.hpp"
#include "wayland/window.hpp"
#include "xdg-shell-server.h"

#include <algorithm>
#include <functional>
#include <gtest/gtest.h>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace minnow::wayland {

using namespace std::chrono_literals;

// Draws a picture that the test can change, and writes down what it is told.
class Owner : public WindowOwner {
  public:
    explicit Owner(std::vector<std::string> *log = nullptr) : log_(log) {}

    void prepare(Changes &next) override {
        ++prepared;
        resize_picture();
        next = std::exchange(changes, {});
        if (on_prepare) {
            on_prepare();
        }
    }
    void paint(const Frame &frame) override {
        ++painted;
        repainted = frame.repaint;
        ASSERT_EQ(frame.size, window->pixel_size());
        for (const auto &area : frame.repaint.areas()) {
            for (int y = area.y; y < area.y + area.height; ++y) {
                std::copy_n(&at(area.x, y), area.width,
                            frame.pixels + std::ptrdiff_t{y} * frame.stride + area.x);
            }
        }
        if (on_paint) {
            on_paint();
        }
    }
    void resized() override {
        ++resizes;
        note("resized");
    }
    void closed() override {
        ++closes;
        note("closed");
        if (on_closed) {
            on_closed();
        }
    }
    void close_requested() override { note("close requested"); }
    void pointer(const PointerEvent &event) override {
        pointers.push_back(event);
        if (on_pointer) {
            on_pointer(event);
        }
    }
    void touch(const TouchEvent &event) override {
        touches.push_back(event);
        if (on_touch) {
            on_touch(event);
        }
    }
    void keyboard_focus(bool focused) override {
        note(focused ? "focus" : "no focus");
        if (on_focus) {
            on_focus(focused);
        }
    }
    void key(const KeyEvent &event) override {
        keys.push_back(event);
        texts.emplace_back(event.text);
        keys.back().text = {};
        if (on_key) {
            on_key(event);
        }
    }
    void edit_text(const TextEdit &edit) override {
        edits.push_back("-" + std::to_string(edit.delete_before) + "/" +
                        std::to_string(edit.delete_after) + " +" + std::string(edit.insert) + " [" +
                        std::string(edit.preedit) + "] " + std::to_string(edit.preedit_begin) +
                        ".." + std::to_string(edit.preedit_end));
        if (on_edit) {
            on_edit(edit);
        }
    }

    // Changes a part of the picture and asks for a frame.
    void draw(const Area &area, std::uint32_t color) {
        resize_picture();
        for (int y = area.y; y < area.y + area.height; ++y) {
            std::fill_n(&at(area.x, y), area.width, color);
        }
        changes.damage.add(area);
        window->request_frame();
    }
    std::uint32_t &at(int x, int y) {
        return picture.at(static_cast<std::size_t>(y) * static_cast<std::size_t>(size.width) +
                          static_cast<std::size_t>(x));
    }

    Window *window = nullptr;
    Changes changes;
    Size size;
    std::vector<std::uint32_t> picture;
    std::uint32_t background = 0xff202020;
    Damage repainted;
    int prepared = 0, painted = 0, resizes = 0, closes = 0;
    std::vector<PointerEvent> pointers;
    std::vector<TouchEvent> touches;
    std::vector<KeyEvent> keys;
    std::vector<std::string> texts, edits, notes;
    std::function<void()> on_prepare, on_paint, on_closed;
    std::function<void(const PointerEvent &)> on_pointer;
    std::function<void(const TouchEvent &)> on_touch;
    std::function<void(const KeyEvent &)> on_key;
    std::function<void(bool)> on_focus;
    std::function<void(const TextEdit &)> on_edit;

  private:
    void note(const std::string &text) {
        notes.push_back(text);
        if (log_ != nullptr) {
            log_->push_back(text);
        }
    }
    void resize_picture() {
        if (window->pixel_size() != size) {
            size = window->pixel_size();
            picture.assign(static_cast<std::size_t>(size.width) *
                               static_cast<std::size_t>(size.height),
                           background);
        }
    }
    std::vector<std::string> *log_;
};

class WaylandTest : public testing::Test {
  protected:
    void SetUp() override { start({}); }

    void start(test::Compositor::Options options) {
        connection.reset();
        compositor = std::make_unique<test::Compositor>(*loop, std::move(options));
        connect();
    }
    void connect() {
        lost.reset();
        auto connected = Connection::connect(*loop, compositor->connect());
        ASSERT_TRUE(connected) << connected.error().message;
        connection = std::move(*connected);
        listeners.lost =
            connection->on_lost.listen([this](const Error &error) { lost = error.message; });
        listeners.problem = connection->on_problem.listen(
            [this](const Error &error) { problems.push_back(error.message); });
        until([this] { return connection->ready() || lost; });
        ASSERT_TRUE(connection->ready());
    }

    void TearDown() override {
        if (connection && !expect_loss) {
            EXPECT_FALSE(lost) << *lost;
            if (!lost) {
                settle();
                EXPECT_EQ(compositor->surfaces.size(), 0U) << "a window was left behind";
            }
        }
        connection.reset();
        EXPECT_EQ(compositor->faults, std::vector<std::string>());
        EXPECT_EQ(problems, expected_problems);
    }

    void until(const std::function<bool()> &condition) {
        const auto deadline = Loop::Clock::now() + 20s;
        while (!condition()) {
            ASSERT_LT(Loop::Clock::now(), deadline) << "nothing happened";
            loop->turn(50ms);
        }
    }
    // Runs until both sides have handled everything the other one said.
    void settle() {
        for (int i = 0; i < 3 && !lost; ++i) {
            bool done = false;
            connection->after_sync([&] { done = true; });
            until([&] { return done || lost; });
        }
    }

    // A bar at the top of the monitor.
    static LayerWindow::Options bar(int height = 30) {
        return {.name = "bar",
                .anchors = {.top = true, .left = true, .right = true},
                .size = {0, height},
                .reserve = height};
    }
    std::unique_ptr<LayerWindow> show(Owner &owner, LayerWindow::Options options) {
        auto window = std::make_unique<LayerWindow>(*connection, owner, std::move(options));
        owner.window = window.get();
        const auto shown = window->show();
        EXPECT_TRUE(shown) << shown.error().message;
        settle();
        return window;
    }
    // What is on the screen is what the owner drew.
    static void expect_picture(const test::Surface &surface, const Owner &owner) {
        EXPECT_EQ(surface.pixels, owner.size);
        EXPECT_TRUE(surface.content == owner.picture);
    }

    std::unique_ptr<Loop> loop = std::move(*Loop::create());
    std::unique_ptr<test::Compositor> compositor;
    std::unique_ptr<Connection> connection;
    std::optional<std::string> lost;
    bool expect_loss = false;
    std::vector<std::string> problems, expected_problems;
    struct {
        Signal<const Error &>::Listener lost, problem;
    } listeners;
};

} // namespace minnow::wayland
