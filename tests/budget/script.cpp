// What configs cost.
//
//   script-cost        prints the memory of Lua, elements and functions, and how
//                      long a config with 300 lines takes to load
//   script-cost idle   loads such a config, then stays idle until it is stopped, so
//                      that tools/measure can watch it
#include "base/loop.hpp"
#include "script/element.hpp"
#include "script/engine.hpp"
#include "script/types.hpp"
#include "script/window.hpp"
#include "text/text.hpp"

#include <algorithm>
#include <chrono>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <exception>
#include <malloc.h>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

namespace minnow::script {
namespace {

using Clock = std::chrono::steady_clock;

double used_kib() {
    const auto info = mallinfo2();
    return static_cast<double>(info.uordblks + info.hblkhd) / 1024;
}

// A window is filled at once, but never drawn.
class Shell final : public WindowHost, public ui::Host {
  public:
    explicit Shell(Loop &loop) : reactor_(loop), modules_(loop) {
        auto engine = Engine::create({
            .modules = &modules_,
            .elements = &context_,
            .windows = this,
            .problem =
                [](const Problem &problem) {
                    std::fprintf(stderr, "%d: %s\n", problem.line, problem.message.c_str());
                    std::exit(EXIT_FAILURE);
                },
        });
        if (!engine) {
            std::fprintf(stderr, "%s\n", engine.error().message.c_str());
            std::exit(EXIT_FAILURE);
        }
        engine_ = std::move(*engine);
    }
    ~Shell() override {
        filled_.clear();
        engine_.reset();
        Reactor::run_effects();
    }
    Shell(const Shell &) = delete;
    Shell &operator=(const Shell &) = delete;

    void run(const std::string &text) {
        engine_->run_text(text, "init.lua");
        Reactor::run_effects();
        for (auto *window : waiting_) {
            auto &entry = *filled_.emplace_back(std::make_unique<Filled>(context_, *this));
            entry.content = window->fill(entry.tree.root(), [](lua_State *state) {
                lua_newtable(state);
                return 1;
            });
            Reactor::run_effects();
        }
        waiting_.clear();
        engine_->collect_garbage();
    }

    void added(Window &window) override { waiting_.push_back(&window); }
    void changed(Window & /*window*/) override {}
    void removed(Window & /*window*/) noexcept override { filled_.clear(); }
    void request_frame() override {}
    void wake_at(std::optional<ui::Time> /*time*/) override {}
    bool handle(ui::Node & /*node*/, std::uint32_t /*callback*/,
                const ui::Event & /*event*/) override {
        return true;
    }
    std::size_t elements() const { return context_.node_count(); }

  private:
    struct Filled {
        Filled(ui::Context &context, ui::Host &host) : tree(context, host) {}
        ui::Tree tree;
        std::unique_ptr<Content> content;
    };
    Reactor reactor_;
    Modules modules_;
    std::unique_ptr<text::Engine> text_ = text::Engine::create().value();
    ui::Context context_{*text_};
    std::unique_ptr<Engine> engine_;
    std::vector<Window *> waiting_;
    std::vector<std::unique_ptr<Filled>> filled_;
};

constexpr std::string_view head = "local minnow = require('minnow')\n"
                                  "local ui = require('minnow.ui')\n"
                                  "local time = require('minnow.time')\n"
                                  "local state = minnow.state { open = false, count = 0 }\n";

// A bar with 32 groups of 9 lines. One in four shows something that changes.
std::string large_config() {
    std::string text(head);
    text += "ui.bar { height = 32, content = function(monitor)\n  return ui.row {\n    gap = 8,\n";
    for (int i = 0; i < 32; ++i) {
        const auto number = std::to_string(i);
        text += "    ui.button {\n      padding = { 4, 10 }, radius = 6,\n"
                "      background = '#313244',\n      hover = { background = '#45475a' },\n"
                "      ui.icon { name = 'icon-" +
                number + "' },\n";
        text += i % 4 == 0 ? "      ui.text { function() return 'Clicks ' .. state.count end },\n"
                           : "      ui.text { 'Button " + number + "' },\n";
        text += "      visible = function() return not state.open end,\n"
                "      on_click = function() state.count = state.count + " +
                number + " end,\n    },\n";
    }
    return text + "  }\nend }\n";
}

// The bytes that each of many costs.
double each(Loop &loop, const std::string &with, const std::string &without) {
    constexpr int count = 2000;
    const auto measure = [&](const std::string &body) {
        Shell shell(loop);
        const double before = used_kib();
        shell.run(std::string(head) + "local many = " + std::to_string(count) + "\n" + body);
        return used_kib() - before;
    };
    return (measure(with) - measure(without)) * 1024 / count;
}

void print_costs(Loop &loop) {
    {
        const double before = used_kib();
        Shell shell(loop);
        const double empty = used_kib();
        std::printf("Lua with all bindings, no config   %7.0f KiB\n", empty - before);
        shell.run(std::string(head));
        std::printf("after loading three modules        %7.0f KiB\n", used_kib() - before);
    }
    const std::string start = "ui.bar { content = function() local list = {} for i = 1, many do ";
    const std::string end = " end return ui.row(list) end }";
    const std::string plain = start + "list[i] = ui.text { 'x' }" + end;
    std::printf("text element                       %7.0f bytes\n", each(loop, plain, start + end));
    std::printf(
        "function for an option             %7.0f bytes\n",
        each(loop, start + "list[i] = ui.text { function() return state.count end }" + end, plain));
    std::printf("handler                            %7.0f bytes\n",
                each(loop,
                     start + "list[i] = ui.text { 'x', on_click = function() print(i) end }" + end,
                     plain));
    std::printf(
        "minnow.watch                       %7.0f bytes\n",
        each(loop, "for i = 1, many do minnow.watch(function() return state.count end) end", ""));
    const auto config = large_config();
    double best = 1000;
    for (int i = 0; i < 20; ++i) {
        Shell shell(loop);
        const auto start_time = Clock::now();
        shell.run(config);
        best = std::min(
            best, std::chrono::duration<double, std::milli>(Clock::now() - start_time).count());
        if (i == 0) {
            std::printf("config with %td lines, %zu elements: %.0f KiB\n",
                        std::ranges::count(config, '\n'), shell.elements(), used_kib());
        }
    }
    std::printf("time to load it                    %7.2f ms\n", best);
}

} // namespace
} // namespace minnow::script

namespace {

int run(const std::string_view mode) {
    using namespace minnow;
    const auto loop = Loop::create();
    if (!loop) {
        return EXIT_FAILURE;
    }
    if (mode.empty()) {
        script::print_costs(**loop);
        return EXIT_SUCCESS;
    }
    if (mode != "idle") {
        return 2;
    }
    const auto signals = Signals::create(**loop, {SIGTERM, SIGINT}, [&](int) { (*loop)->quit(); });
    script::Shell shell(**loop);
    shell.run(script::large_config());
    malloc_trim(0);
    return (*loop)->run();
}

} // namespace

int main(int argc, char **argv) {
    try {
        return run(argc > 1 ? argv[1] : "");
    } catch (const std::exception &error) {
        std::fprintf(stderr, "%s\n", error.what());
        return EXIT_FAILURE;
    }
}
