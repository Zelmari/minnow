#pragma once

#include "shell/shell.hpp"
#include "support/compositor.hpp"

#include <chrono>
#include <filesystem>
#include <fstream>
#include <functional>
#include <gtest/gtest.h>
#include <linux/input-event-codes.h>
#include <memory>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>
#include <xkbcommon/xkbcommon.h>

namespace minnow::shell {

using namespace std::chrono_literals;

// Minnow with a config, connected to a compositor inside the test program.
class ShellTest : public testing::Test {
  protected:
    static std::string keymap() {
        auto *context = xkb_context_new(XKB_CONTEXT_NO_FLAGS);
        const xkb_rule_names names{.rules = nullptr,
                                   .model = nullptr,
                                   .layout = "us",
                                   .variant = nullptr,
                                   .options = nullptr};
        auto *map = xkb_keymap_new_from_names(context, &names, XKB_KEYMAP_COMPILE_NO_FLAGS);
        char *text = xkb_keymap_get_as_string(map, XKB_KEYMAP_FORMAT_TEXT_V1);
        std::string result(text);
        std::free(text);
        xkb_keymap_unref(map);
        xkb_context_unref(context);
        return result;
    }

    ShellTest() {
        std::string name =
            (std::filesystem::temp_directory_path() / "minnow-shell-XXXXXX").string();
        if (!mkdtemp(name.data())) {
            throw std::runtime_error("no folder");
        }
        folder = name;
        seat().keymap = keymap();
    }
    ~ShellTest() override {
        shell.reset();
        std::filesystem::remove_all(folder);
    }

    void TearDown() override {
        if (shell && !expect_loss) {
            settle();
        }
        shell.reset();
        EXPECT_EQ(compositor->faults, std::vector<std::string>());
        EXPECT_EQ(messages, expected);
    }

    void write(std::string_view text, const std::string &name = "init.lua") const {
        std::ofstream(folder / name, std::ios::binary) << text;
    }
    // Replaces modules. The config runs later.
    virtual void provide(script::Modules & /*modules*/) {}
    // Starts Minnow with this config and waits until everything is drawn.
    void start(std::string_view text) {
        write(text);
        auto connected = wayland::Connection::connect(*loop, compositor->connect());
        ASSERT_TRUE(connected) << connected.error().message;
        connection = connected->get();
        auto created = Shell::create(*loop, std::move(*connected),
                                     {.config = {.folder = folder.string()},
                                      .gpu = gpu,
                                      .program = program,
                                      .log = [this](script::Engine::Level, std::string_view line) {
                                          messages.emplace_back(line);
                                      }});
        ASSERT_TRUE(created) << created.error().message;
        shell = std::move(*created);
        provide(shell->modules());
        until([this] { return connection->ready(); });
        settle();
    }

    void until(const std::function<bool()> &condition) {
        const auto deadline = Loop::Clock::now() + 20s;
        while (!condition()) {
            if (Loop::Clock::now() > deadline) {
                throw std::runtime_error("nothing happened");
            }
            loop->turn(50ms);
        }
    }
    // Runs until both sides have handled everything the other one said.
    void settle() {
        for (int i = 0; i < 4; ++i) {
            bool done = false;
            connection->after_sync([&] { done = true; });
            until([&] { return done; });
        }
    }

    // Runs a command of the config, as a key binding would.
    std::string command(const std::string &name, const std::string &argument = {}) {
        const auto result = shell->config()->engine().run_command(name, {argument});
        EXPECT_TRUE(result) << result.error().message;
        settle();
        return result.value_or("");
    }

    test::Seat &seat() { return *compositor->seats.front(); }
    void click(test::Surface &surface, double x, double y) {
        seat().enter(surface, x, y);
        settle();
        press();
    }
    void press() {
        seat().button(BTN_LEFT, true);
        seat().button(BTN_LEFT, false);
        settle();
    }
    void tap_key(std::uint32_t key) {
        seat().key(key, true);
        seat().key(key, false);
        settle();
    }
    // Windows with this name, in the order in which they appeared.
    std::vector<test::Surface *> windows(std::string_view name) const {
        std::vector<test::Surface *> found;
        for (std::size_t i = 0; i < compositor->window_count(); ++i) {
            auto *window = compositor->window(i);
            if (window->layer.name == name) {
                found.push_back(window);
            }
        }
        return found;
    }
    test::Surface &window(std::string_view name) const {
        const auto found = windows(name);
        if (found.size() != 1) {
            throw std::runtime_error(std::to_string(found.size()) + " windows are called " +
                                     std::string(name));
        }
        return *found.front();
    }

    std::filesystem::path folder;
    // The graphics card belongs to whoever is using this computer, so nothing here loads
    // the real module with its own options.
    gpu::Gpu::Options gpu{.module = "/no/graphics/driver/in/tests"};
    std::string program; // that checks a config before a reload
    std::unique_ptr<Loop> loop = std::move(*Loop::create());
    std::unique_ptr<test::Compositor> compositor = std::make_unique<test::Compositor>(*loop);
    wayland::Connection *connection = nullptr;
    std::unique_ptr<Shell> shell;
    std::vector<std::string> messages, expected;
    bool expect_loss = false;
};

// A pixel as the compositor has it.
constexpr std::uint32_t red = 0xffff0000, green = 0xff00ff00, blue = 0xff0000ff;

} // namespace minnow::shell
