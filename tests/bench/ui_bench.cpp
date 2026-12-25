// How long layout takes, and how much memory elements need.
//
//   meson setup build-release --buildtype=release -Db_lto=true
//   meson compile -C build-release bench-ui && build-release/tests/bench/bench-ui
//
// Times are medians in microseconds.

#include "paint/raster.hpp"
#include "ui/tree.hpp"

#include <algorithm>
#include <array>
#include <chrono>
#include <cstdio>
#include <functional>
#include <malloc.h>
#include <string>
#include <vector>

namespace {

using namespace minnow;
using namespace minnow::ui;

class Window final : public Host {
  public:
    explicit Window(text::Engine &text, int width = 3840, int height = 36)
        : context(text), tree(context, *this), pixels_(static_cast<std::size_t>(width * height)),
          width_(width), height_(height) {
        tree.resize(width, height, 1);
        tree.show();
    }
    void request_frame() override { ++frames; }
    void wake_at(std::optional<Time> /*time*/) override {}
    bool handle(Node & /*node*/, std::uint32_t /*callback*/, const Event & /*event*/) override {
        return true;
    }
    void fill_row(Node & /*list*/, std::uint32_t /*callback*/, std::size_t index,
                  Node &row) override {
        row.append(context.create(Type::text))
            ->set(Prop::text, Value::text("Application " + std::to_string(index)));
    }
    const Damage &update() { return tree.update(now += std::chrono::milliseconds(16)); }
    void paint(std::span<const paint::Area> areas) {
        raster_.begin({pixels_.data(), width_, height_, width_}, areas);
        tree.paint(raster_, areas);
        raster_.end();
    }

    Context context;
    Tree tree;
    Time now = Time() + std::chrono::seconds(1);
    int frames = 0;

  private:
    paint::Raster raster_;
    std::vector<std::uint32_t> pixels_;
    int width_, height_;
};

double median(const std::function<void()> &run) {
    std::vector<double> times;
    run();
    const auto end = Clock::now() + std::chrono::milliseconds(300);
    while (times.size() < 15 || (times.size() < 20000 && Clock::now() < end)) {
        const auto start = Clock::now();
        run();
        times.push_back(std::chrono::duration<double, std::micro>(Clock::now() - start).count());
    }
    std::nth_element(times.begin(), times.begin() + static_cast<std::ptrdiff_t>(times.size() / 2),
                     times.end());
    return times[times.size() / 2];
}

Value number(float value) {
    return Value::number(value);
}

Node *button(Node &parent, const std::string &text) {
    Node *node = parent.append(parent.context().create(Type::button));
    node->set(Prop::text, Value::text(text));
    node->set(Prop::padding, Value::edges({4, 10, 4, 10}));
    node->set(Prop::radius, number(6));
    node->set(Prop::background, Value::color({44, 48, 62, 255}));
    node->set(Prop::background, Value::color({64, 68, 82, 255}), State::hover);
    node->set(Prop::on_click, Value::callback(1));
    return node;
}

// 60 elements: groups of buttons, icons and labels.
std::vector<Node *> build_bar(Tree &tree) {
    Node *bar = tree.root().append(tree.root().context().create(Type::row));
    bar->set(Prop::grow, number(1));
    bar->set(Prop::align, Value::choice(Align::center));
    bar->set(Prop::gap, number(6));
    std::vector<Node *> labels;
    for (int group = 0; group < 6; ++group) {
        Node *row = bar->append(bar->context().create(Type::row));
        row->set(Prop::gap, number(4));
        row->set(Prop::align, Value::choice(Align::center));
        for (int i = 0; i < 3; ++i) {
            button(*row, "Button " + std::to_string(i));
            Node *icon = row->append(row->context().create(Type::icon));
            icon->set(Prop::name, Value::text("icon"));
            Node *label = row->append(row->context().create(Type::text));
            label->set(Prop::text, Value::text("12:3" + std::to_string(i)));
            labels.push_back(label);
        }
    }
    return labels;
}

std::size_t used() {
    return mallinfo2().uordblks + mallinfo2().hblkhd;
}

void times(text::Engine &text) {
    Window window(text);
    const auto labels = build_bar(window.tree);
    window.update();
    std::printf("bar with %zu elements\n", window.context.node_count());
    const auto line = [](const char *name, double time) {
        std::printf("  %-44s %8.1f\n", name, time);
    };
    line("show: all layout, texts from the cache", median([&] {
             window.tree.hide();
             window.tree.show();
             window.update();
         }));
    int turn = 0;
    line("new width of the window", median([&] {
             window.tree.resize(3840 - ++turn % 2, 36, 1);
             window.update();
         }));
    line("another label of the same width, to damage", median([&] {
             labels[7]->set(Prop::text, Value::text(++turn % 2 == 0 ? "12:35" : "12:36"));
             window.update();
         }));
    line("the same, and drawing it", median([&] {
             labels[7]->set(Prop::text, Value::text(++turn % 2 == 0 ? "12:35" : "12:36"));
             window.paint(window.update().areas());
         }));
    line("another label of another width, to damage", median([&] {
             labels[7]->set(Prop::text, Value::text(++turn % 2 == 0 ? "12:35" : "112:36"));
             window.update();
         }));
    line("another color, to damage", median([&] {
             labels[7]->set(Prop::color,
                            Value::color({static_cast<std::uint8_t>(++turn % 2), 0, 0, 255}));
             window.update();
         }));
    line("pointer moves over the bar", median([&] {
             window.tree.pointer_move({static_cast<float>(++turn % 600), 18}, window.now);
             window.update();
         }));
    line("nothing to do", median([&] { window.update(); }));

    Window popup(text, 400, 600);
    Node *list = popup.tree.root().append(popup.context.create(Type::list));
    list->set(Prop::grow, number(1));
    list->set(Prop::count, number(10000));
    list->set(Prop::on_row, Value::callback(1));
    popup.update();
    std::printf("list with 10000 rows, %zu elements\n", popup.context.node_count());
    line("scroll by a row", median([&] {
             list->scroll_to(static_cast<double>(++turn % 9000) * 32);
             popup.update();
         }));
}

void memory(text::Engine &text) {
    constexpr std::size_t count = 2000;
    Window window(text, 1920, 32000);
    Node *column = window.tree.root().append(window.context.create(Type::column));
    // Fonts, glyphs and shaped texts are shared. They are not counted here.
    std::vector<Node *> nodes;
    const auto fill = [&] {
        for (std::size_t i = 0; i < count; ++i) {
            nodes.push_back(button(*column, "Label " + std::to_string(i % 100)));
        }
    };
    fill();
    window.update();
    column->remove_children();
    nodes.clear();
    nodes.reserve(count);
    window.update();
    const std::size_t before = used();
    fill();
    const std::size_t made = used();
    window.update();
    const std::size_t shown = used();
    window.tree.hide();
    const std::size_t hidden = used();
    column->remove_children();
    const std::size_t gone = used();
    const auto line = [&](const char *name, std::size_t bytes) {
        std::printf("  %-44s %8.0f\n", name,
                    (static_cast<double>(bytes) - static_cast<double>(before)) /
                        static_cast<double>(count));
    };
    std::printf("bytes for each button with style, hover color, handler and label\n");
    std::printf("  %-44s %8zu\n", "the element alone", sizeof(Node));
    line("created", made);
    line("on screen, with its layout and shaped text", shown);
    line("in a hidden window", hidden);
    line("left after removing it", gone);
}

} // namespace

int main() {
    auto text = text::Engine::create();
    if (!text) {
        std::fprintf(stderr, "%s\n", text.error().message.c_str());
        return 1;
    }
    times(**text);
    memory(**text);
}
