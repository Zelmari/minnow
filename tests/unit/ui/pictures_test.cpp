#include "support.hpp"

#include "paint/raster.hpp"
#include "support/picture.hpp"

#include <gtest/gtest.h>

#include <cstdlib>
#include <filesystem>

// Whole windows, drawn by the real painter. The accepted pictures use letters
// that are only boxes, because every computer has other fonts. To see the same
// windows with real text, run this with MINNOW_SHOW_PICTURES=/some/folder.
namespace minnow::ui {
namespace {

using namespace test;
using Pixels = minnow::test::Picture;

// An icon that is a ring, sharp in any size.
class RingIcons final : public Pictures {
    class Ring final : public ui::Picture {
      public:
        Ring(int side, bool single) : single_(single) {
            image_.width = image_.height = image_.stride = side;
            pixels_.resize(static_cast<std::size_t>(side) * static_cast<std::size_t>(side));
            const float middle = static_cast<float>(side) / 2;
            for (int y = 0; y < side; ++y) {
                for (int x = 0; x < side; ++x) {
                    const float from = std::hypot(static_cast<float>(x) + 0.5F - middle,
                                                  static_cast<float>(y) + 0.5F - middle);
                    const float cover = std::clamp(middle - from, 0.F, 1.F) *
                                        std::clamp(from - middle * 0.55F, 0.F, 1.F);
                    const auto level = static_cast<std::uint32_t>(std::lround(cover * 255));
                    pixels_[static_cast<std::size_t>(y * side + x)] =
                        level << 24U | (single ? 0 : level * 3 / 4) << 16U |
                        (single ? 0 : level / 2) << 8U | (single ? 0 : level / 5);
                }
            }
            image_.pixels = pixels_.data();
            image_.id = 1;
        }
        const paint::Image *image() const noexcept override { return &image_; }
        paint::Point natural_size() const noexcept override {
            return {static_cast<float>(image_.width), static_cast<float>(image_.height)};
        }
        bool single_color() const noexcept override { return single_; }

      private:
        std::vector<std::uint32_t> pixels_;
        paint::Image image_{};
        bool single_;
    };

  public:
    std::unique_ptr<ui::Picture> request(const Request &request, Handle /*element*/) override {
        const float side = static_cast<float>(request.width) * request.scale;
        return std::make_unique<Ring>(std::max(static_cast<int>(std::lround(side)), 1),
                                      request.source != "app");
    }
};

class Screen final : public Host {
  public:
    Screen(text::Engine &text, int width, int height, float scale)
        : context(text, &pictures_), tree(context, *this),
          picture(static_cast<int>(std::lround(static_cast<float>(width) * scale)),
                  static_cast<int>(std::lround(static_cast<float>(height) * scale))) {
        tree.resize(picture.width, picture.height, scale);
        tree.keyboard_enter();
        tree.show();
    }
    void draw(Pixels &into, std::span<const paint::Area> areas) {
        raster_.begin({into.pixels.data(), into.width, into.height, into.width}, areas);
        tree.paint(raster_, areas);
        raster_.end();
    }
    void frame(Clock::duration later = 16ms) {
        now += later;
        wanted_ = false;
        const Damage &damage = tree.update(now);
        draw(picture, damage.areas());
    }
    void settle() {
        do {
            frame();
        } while (wanted_);
    }
    Pixels whole() {
        Pixels all(picture.width, picture.height);
        const paint::Area area{0, 0, all.width, all.height};
        draw(all, {&area, 1});
        return all;
    }

    void request_frame() override { wanted_ = true; }
    void wake_at(std::optional<Time> /*time*/) override {}
    bool handle(Node & /*node*/, std::uint32_t /*callback*/, const Event & /*event*/) override {
        return true;
    }
    void fill_row(Node & /*list*/, std::uint32_t /*callback*/, std::size_t index,
                  Node &row) override {
        Node *line = row.append(context.create(Type::row));
        line->set(Prop::padding, px(6));
        line->set(Prop::gap, px(8));
        line->set(Prop::align, Value::choice(Align::center));
        line->set(Prop::radius, px(6));
        if (index == 1) {
            line->set(Prop::background, Value::color({70, 110, 200, 255}));
        }
        Node *icon = line->append(context.create(Type::icon));
        icon->set(Prop::name, Value::text("app"));
        icon->set(Prop::size, px(20));
        Node *text = line->append(context.create(Type::text));
        text->set(Prop::text, Value::text("Application " + std::to_string(index)));
    }

  private:
    RingIcons pictures_;
    paint::Raster raster_;
    bool wanted_ = false;

  public:
    Time now = Time() + 1000s;
    Context context;
    Tree tree;
    Pixels picture;
};

Node *add(Node &parent, Type type) {
    return parent.append(parent.context().create(type));
}

Node *label(Node &parent, std::string_view text) {
    Node *node = add(parent, Type::text);
    node->set(Prop::text, Value::text(text));
    return node;
}

constexpr paint::Color dark{24, 26, 34, 255};
constexpr paint::Color raised{44, 48, 62, 255};
constexpr paint::Color accent{90, 140, 240, 255};

void build_bar(Tree &tree) {
    Node &root = tree.root();
    root.set(Prop::size, px(13));
    Node *bar = add(root, Type::row);
    bar->set(Prop::grow, px(1));
    bar->set(Prop::background, Value::color(dark));
    bar->set(Prop::padding_left, px(6));
    bar->set(Prop::padding_right, px(6));
    bar->set(Prop::align, Value::choice(Align::center));
    bar->set(Prop::gap, px(6));
    Node *spaces = add(*bar, Type::row);
    spaces->set(Prop::gap, px(4));
    for (int i = 1; i <= 4; ++i) {
        Node *space = add(*spaces, Type::button);
        space->set(Prop::text, Value::text(std::to_string(i)));
        space->set(Prop::width, px(22));
        space->set(Prop::height, px(20));
        space->set(Prop::radius, px(6));
        space->set(Prop::background, Value::color(i == 2 ? accent : raised));
    }
    add(*bar, Type::separator)->set(Prop::background, Value::color({90, 95, 110, 255}));
    Node *title = label(*bar, "Editor \u2014 a document with a very long name that never fits");
    title->set(Prop::grow, px(1));
    title->set(Prop::basis, px(0));
    title->set(Prop::color, Value::color({200, 205, 220, 255}));
    for (const std::string_view name : {"wifi", "sound"}) {
        Node *icon = add(*bar, Type::icon);
        icon->set(Prop::name, Value::text(name));
        icon->set(Prop::size, px(16));
    }
    Node *load = add(*bar, Type::graph);
    load->set(Prop::width, px(40));
    load->set(Prop::height, px(18));
    load->set(Prop::color, Value::color(accent));
    load->set(Prop::fill_color, Value::color({90, 140, 240, 80}));
    load->set(Prop::points, Value::numbers(std::vector<float>{10, 30, 25, 60, 90, 40, 45, 20}));
    label(*bar, "14:05")->set(Prop::weight, px(700));
}

void build_controls(Tree &tree) {
    Node &root = tree.root();
    root.set(Prop::size, px(13));
    root.set(Prop::padding, px(16));
    root.set(Prop::background, Value::color({120, 140, 150, 255}));
    Node *card = add(root, Type::column);
    card->set(Prop::background, Value::color(dark));
    card->set(Prop::radius, px(14));
    card->set(Prop::padding, px(14));
    card->set(Prop::gap, px(12));
    card->set(Prop::border_width, px(1));
    card->set(Prop::border_color, Value::color({80, 86, 104, 255}));
    const paint::Shadow shadow{
        .x = 0, .y = 4, .blur = 14, .spread = 0, .color = {0, 0, 0, 140}, .inside = false};
    card->set(Prop::shadow, Value::shadows({&shadow, 1}));

    Node *top = add(*card, Type::row);
    top->set(Prop::align, Value::choice(Align::center));
    top->set(Prop::gap, px(12));
    Node *meter = add(*top, Type::box);
    meter->set(Prop::align, Value::choice(Align::center));
    meter->set(Prop::justify, Value::choice(Justify::center));
    Node *ring = add(*meter, Type::ring);
    ring->set(Prop::size, px(52));
    ring->set(Prop::value, px(72));
    ring->set(Prop::fill_color, Value::color({120, 210, 140, 255}));
    label(*meter, "72")->set(Prop::weight, px(700));
    Node *words = add(*top, Type::column);
    words->set(Prop::grow, px(1));
    label(*words, "Battery")->set(Prop::size, px(16));
    label(*words, "3 h 20 min left")->set(Prop::color, Value::color({150, 156, 175, 255}));
    add(*top, Type::switch_)->set(Prop::checked, Value::boolean(true));
    add(*top, Type::switch_);

    Node *volume = add(*card, Type::slider);
    volume->set(Prop::value, px(40));
    volume->set(Prop::fill_color, Value::color(accent));
    add(*card, Type::separator)->set(Prop::background, Value::color({80, 86, 104, 255}));
    Node *progress = add(*card, Type::progress);
    progress->set(Prop::value, px(65));
    const std::array<paint::Stop, 2> stops{{{0, accent}, {1, {200, 100, 220, 255}}}};
    progress->set(Prop::fill_color, Value::gradient(paint::Fill::Kind::linear, 90, stops));

    Node *entry = add(*card, Type::entry);
    entry->set(Prop::text, Value::text("Some text"));
    entry->set(Prop::padding, px(6));
    entry->set(Prop::radius, px(6));
    entry->set(Prop::background, Value::color(raised));
    entry->set(Prop::autofocus, Value::boolean(true));
    entry->select_all();
    Node *buttons = add(*card, Type::row);
    buttons->set(Prop::gap, px(8));
    buttons->set(Prop::justify, Value::choice(Justify::end));
    for (const std::string_view name : {"Cancel", "Apply"}) {
        Node *button = add(*buttons, Type::button);
        button->set(Prop::text, Value::text(name));
        button->set(Prop::padding, Value::edges({5, 14, 5, 14}));
        button->set(Prop::radius, px(7));
        button->set(Prop::background, Value::color(name == "Apply" ? accent : raised));
    }
}

void build_launcher(Tree &tree) {
    Node &root = tree.root();
    root.set(Prop::size, px(13));
    root.set(Prop::background, Value::color(dark));
    root.set(Prop::padding, px(8));
    root.set(Prop::gap, px(8));
    Node *entry = add(root, Type::entry);
    entry->set(Prop::placeholder, Value::text("Search"));
    entry->set(Prop::padding, px(8));
    entry->set(Prop::radius, px(8));
    entry->set(Prop::background, Value::color(raised));
    entry->set(Prop::autofocus, Value::boolean(true));
    Node *list = add(root, Type::list);
    list->set(Prop::grow, px(1));
    list->set(Prop::basis, px(0));
    list->set(Prop::count, px(1000));
    list->set(Prop::row_height, px(32));
    list->set(Prop::on_row, Value::callback(1));
}

struct Scene {
    const char *name;
    int width, height;
    void (*build)(Tree &);
};
constexpr Scene scenes[] = {
    {"bar", 520, 30, build_bar},
    {"controls", 300, 290, build_controls},
    {"launcher", 240, 200, build_launcher},
};
constexpr float scales[] = {1, 1.25F, 1.5F, 2};

class Windows : public testing::TestWithParam<std::tuple<Scene, float>> {
  protected:
    std::string name() const {
        const auto &[scene, scale] = GetParam();
        return std::string(scene.name) + "-" +
               std::to_string(static_cast<int>(std::lround(scale * 100)));
    }
};

TEST_P(Windows, LookAsAccepted) {
    const auto &[scene, scale] = GetParam();
    FakeText text;
    Screen screen(text, scene.width, scene.height, scale);
    scene.build(screen.tree);
    screen.settle();
    EXPECT_TRUE(minnow::test::matches_picture("ui/" + name(), screen.picture));
}

// Letters may stick out of their line. Changing them must leave nothing behind.
TEST_P(Windows, PartsLookLikeTheWhole) {
    const auto &[scene, scale] = GetParam();
    auto text = text::Engine::create();
    ASSERT_TRUE(text) << text.error().message;
    Screen screen(**text, scene.width, scene.height, scale);
    scene.build(screen.tree);
    screen.settle();
    if (const char *folder = std::getenv("MINNOW_SHOW_PICTURES")) {
        const auto path = std::filesystem::path(folder) / (name() + ".png");
        ASSERT_TRUE(minnow::test::write_png(path.string(), screen.picture));
    }
    std::vector<Node *> texts;
    const auto collect = [&](const auto &self, Node &node) -> void {
        if (node.type() == Type::text || node.type() == Type::button) {
            texts.push_back(&node);
        }
        for (std::size_t i = 0; i < node.child_count(); ++i) {
            self(self, *node.child(i));
        }
    };
    collect(collect, screen.tree.root());
    constexpr std::string_view words[] = {"fjord",
                                          "\u00c5\u0302g\u0327y",
                                          "Jf\u0323f",
                                          "W",
                                          "\u0644\u0644\u0647 \ufdfa",
                                          "\U0001F469\u200d\U0001F680 j",
                                          "",
                                          "Z\u0351\u036b\u0343\u036a\u0302\u036b\u033d\u034f"};
    std::size_t next = 0;
    for (int round = 0; round < 3; ++round) {
        for (Node *node : texts) {
            node->set(Prop::italic, Value::boolean(next % 3 == 0));
            node->set(Prop::underline, Value::boolean(next % 5 == 0));
            if (next % 4 == 0) {
                node->set(Prop::line_height, px(0.7F));
            }
            node->set(Prop::text, Value::text(words[next++ % std::size(words)]));
            screen.frame();
            ASSERT_TRUE(
                minnow::test::same_picture("ui/part-of-" + name(), screen.picture, screen.whole()));
        }
    }
}

INSTANTIATE_TEST_SUITE_P(Scenes, Windows,
                         testing::Combine(testing::ValuesIn(scenes), testing::ValuesIn(scales)),
                         [](const auto &info) {
                             return std::string(std::get<0>(info.param).name) +
                                    std::to_string(static_cast<int>(
                                        std::lround(std::get<1>(info.param) * 100)));
                         });

} // namespace
} // namespace minnow::ui
