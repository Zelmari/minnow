#pragma once

#include "../ui/support.hpp"
#include "fixture.hpp"
#include "script/window.hpp"

#include <algorithm>
#include <memory>
#include <string>
#include <vector>

namespace minnow::script {

// Shows the windows of a config in trees without a screen. Closed windows have
// no tree, as in the shell.
class Stage : public ScriptTest, public WindowHost {
  protected:
    // One window on one monitor.
    struct Shown final : ui::Host {
        Shown(Stage &the_stage, Window &described, std::string name)
            : stage(the_stage), window(described), monitor(std::move(name)),
              tree(the_stage.context, *this) {
            tree.resize(400, 300, 1);
            tree.show();
            tree.keyboard_enter();
            content = window.fill(tree.root(), [this](lua_State *state) {
                lua_newtable(state);
                push(state, monitor);
                lua_setfield(state, -2, "name");
                return 1;
            });
        }
        void request_frame() override { frame_wanted = true; }
        void wake_at(std::optional<ui::Time> /*time*/) override {}
        bool handle(ui::Node &node, std::uint32_t callback, const ui::Event &event) override {
            return stage.engine->elements()->handle(node, callback, event);
        }
        void fill_row(ui::Node &list, std::uint32_t callback, std::size_t index,
                      ui::Node &row) override {
            stage.engine->elements()->fill_row(list, callback, index, row);
        }

        Stage &stage;
        Window &window;
        std::string monitor;
        bool frame_wanted = false;
        ui::Tree tree;
        std::unique_ptr<Content> content; // goes before the tree
    };

    void SetUp() override {
        ScriptTest::SetUp();
        restart_with_windows();
    }
    void TearDown() override {
        engine.reset();
        EXPECT_TRUE(shown.empty());
        EXPECT_EQ(context.node_count(), 0U);
        ScriptTest::TearDown();
    }
    void restart_with_windows(Engine::Options options = {}) {
        options.elements = &context;
        options.windows = this;
        restart(std::move(options));
    }

    // Runs a config. The functions of minnow and minnow.ui are there already.
    bool show(const std::string &text) { return run(std::string(globals) + text); }
    // The same with something inside of a panel, as the function for its content.
    bool show_content(const std::string &before, const std::string &element) {
        return show(before +
                    "\nui.panel { id = 'panel', open = true, content = function() return " +
                    element + " end }");
    }
    // More code for the same config. Only the globals are the same.
    void then(const std::string &code) {
        EXPECT_TRUE(run(globals + code, "later.lua")) << all_problems();
    }
    static constexpr const char *globals =
        "global shared, made, helper "
        "local minnow, ui = require('minnow'), require('minnow.ui')\n";

    // WindowHost
    void added(Window &window) override {
        log += "+" + window.id() + " ";
        waiting.push_back(&window);
    }
    void changed(Window &window) override {
        log += "~" + window.id() + " ";
        waiting.push_back(&window);
    }
    void removed(Window &window) noexcept override {
        std::erase(waiting, &window);
        std::erase_if(shown, [&](const auto &entry) { return &entry->window == &window; });
    }
    // Opens and closes what the config wants, and draws.
    void update() {
        for (int round = 0; round < 10; ++round) {
            Reactor::run_effects();
            for (auto *window : std::exchange(waiting, {})) {
                const bool here = find(window->id()) != nullptr;
                if (here && !window->is_open() && !fading_out) {
                    std::erase_if(shown,
                                  [&](const auto &entry) { return &entry->window == window; });
                } else if (!here && window->is_open()) {
                    for (const auto &monitor : monitors) {
                        shown.push_back(std::make_unique<Shown>(*this, *window, monitor));
                    }
                }
            }
        }
        now += std::chrono::milliseconds(16);
        for (const auto &entry : shown) {
            for (int i = 0; i < 100 && std::exchange(entry->frame_wanted, false); ++i) {
                entry->tree.update(now);
            }
        }
        Reactor::run_effects();
    }
    Shown *find(const std::string &id, std::size_t monitor = 0) {
        for (const auto &entry : shown) {
            if (entry->window.id() == id && entry->monitor == monitors[monitor]) {
                return entry.get();
            }
        }
        return nullptr;
    }

    // "row[text'one' button#ok[text'OK']]", with a minus sign for what is not
    // visible.
    static std::string outline(const ui::Node &node) {
        std::string text = node.get(ui::Prop::visible).boolean() ? "" : "-";
        text += ui::name(node.type());
        if (const auto id = node.get(ui::Prop::id).text(); !id.empty()) {
            text += "#" + std::string(id);
        }
        if (ui::info(ui::Prop::text).accepts(node.type())) {
            text += "'" + std::string(node.get(ui::Prop::text).text()) + "'";
        }
        if (node.child_count() > 0) {
            text += "[";
            for (std::size_t i = 0; i < node.child_count(); ++i) {
                text += (i == 0 ? "" : " ") + outline(*node.child(i));
            }
            text += "]";
        }
        return text;
    }
    // The content of a window, after everything has been updated.
    std::string content(const std::string &id = "panel") {
        update();
        const auto *window = find(id);
        if (!window) {
            return "closed";
        }
        const auto &root = window->tree.root();
        return root.child_count() == 1 ? outline(*root.child(0)) : outline(root);
    }
    ui::Node &node(std::string_view id) {
        update();
        auto *found = engine->elements()->find(id);
        EXPECT_TRUE(found) << id;
        return found ? *found : shown.at(0)->tree.root();
    }
    void click(std::string_view id) {
        auto &target = node(id);
        const auto box = target.box();
        auto &tree = *target.tree();
        tree.pointer_move({box.x + box.width / 2, box.y + box.height / 2}, now);
        tree.pointer_button(ui::Button::left, true, {}, now);
        tree.pointer_button(ui::Button::left, false, {}, now);
        update();
    }
    void press(const std::string &window, ui::Key key, std::string_view text = {}) {
        update();
        find(window)->tree.key_press({.key = key, .text = text, .modifiers = {}, .repeat = false},
                                     now);
        update();
    }

    ui::test::FakeText text_engine;
    ui::Context context{text_engine};
    std::vector<std::string> monitors{"DP-1"};
    std::vector<Window *> waiting;
    std::vector<std::unique_ptr<Shown>> shown;
    std::string log;
    bool fading_out = false; // closed windows stay for now
    ui::Time now = ui::Time() + std::chrono::seconds(1000);
};

} // namespace minnow::script
