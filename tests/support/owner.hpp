#pragma once

#include "wayland/window.hpp"

#include <algorithm>
#include <functional>
#include <gtest/gtest.h>
#include <string>
#include <utility>
#include <vector>

namespace minnow::wayland {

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
    void keyboard_state(const KeyboardState &state) override {
        states.push_back(state);
        if (on_state) {
            on_state(state);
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
    std::vector<KeyboardState> states;
    std::vector<std::string> texts, edits, notes;
    std::function<void()> on_prepare, on_paint, on_closed;
    std::function<void(const PointerEvent &)> on_pointer;
    std::function<void(const TouchEvent &)> on_touch;
    std::function<void(const KeyEvent &)> on_key;
    std::function<void(bool)> on_focus;
    std::function<void(const KeyboardState &)> on_state;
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

} // namespace minnow::wayland
