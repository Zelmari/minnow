#include "paint/raster.hpp"
#include "support.hpp"

#include <gtest/gtest.h>

namespace minnow::ui {
namespace {

using namespace test;

using Areas = std::vector<paint::Area>;

Areas areas(const Damage &damage) {
    return {damage.areas().begin(), damage.areas().end()};
}

struct Card {
    explicit Card(float scale = 1) : window(200, 100, scale) {
        node = window.add(Type::box);
        node->set(Prop::position, Value::choice(Position::absolute));
        node->set(Prop::left, px(20));
        node->set(Prop::top, px(20));
        node->set(Prop::width, px(40));
        node->set(Prop::height, px(20));
        node->set(Prop::background, Value::color({10, 20, 30, 255}));
        window.frame();
    }
    Window window;
    Node *node;
};

TEST(Paint, DamageIsExactlyWhatChanged) {
    Card card;
    Window &window = card.window;
    card.node->set(Prop::background, Value::color({1, 2, 3, 255}));
    EXPECT_EQ(areas(window.frame()), (Areas{{20, 20, 40, 20}}));
    // Both places when it moves.
    card.node->set(Prop::left, px(100));
    EXPECT_EQ(areas(window.frame()), (Areas{{20, 20, 40, 20}, {100, 20, 40, 20}}));
    window.check_picture();
    // Nothing for the same value, or for properties that cannot be seen.
    card.node->set(Prop::left, px(100));
    card.node->set(Prop::label, Value::text("a card"));
    card.node->set(Prop::on_click, window.note());
    EXPECT_TRUE(window.frame().empty());
    // Nothing outside of the window.
    card.node->set(Prop::left, px(190));
    EXPECT_EQ(areas(window.frame()), (Areas{{100, 20, 40, 20}, {190, 20, 10, 20}}));
    card.node->set(Prop::left, px(500));
    window.frame();
    card.node->set(Prop::background, Value::color({9, 9, 9, 255}));
    EXPECT_TRUE(window.frame().empty());
}

TEST(Paint, DamageHasTheShadowToo) {
    Card card(2);
    Window &window = card.window;
    const paint::Shadow shadow{
        .x = 0, .y = 4, .blur = 8, .spread = 1, .color = {0, 0, 0, 99}, .inside = false};
    card.node->set(Prop::shadow, Value::shadows({&shadow, 1}));
    const Areas now = areas(window.frame());
    ASSERT_EQ(now.size(), 1U);
    // The box is at 40, 40 with 80 x 40 real pixels. The blur reaches 24 of them.
    const paint::Area area = now[0];
    EXPECT_LE(area.x, 40 - 26);
    EXPECT_GE(area.x, 40 - 28);
    EXPECT_LE(area.y, 40 + 8 - 26);
    EXPECT_GE(area.y + area.height, 80 + 8 + 26 > 100 ? 100 : 114);
    window.check_picture();
    card.node->remove();
    window.frame();
    window.check_picture();
    EXPECT_EQ(window.canvas.at(20, 50).alpha, 0);
}

TEST(Damage, RingGoesWhenTheConfigSaysHowFocusLooks) {
    Card card;
    Window &window = card.window;
    card.node->set(Prop::on_click, window.note());
    card.node->set(Prop::focus_offset, px(3));
    card.node->focus();
    window.frame();
    // It cannot be seen by itself, but there is no ring any more.
    card.node->set(Prop::radius, px(0), State::focused);
    window.frame();
    window.check_picture();
    card.node->unset(Prop::radius, State::focused);
    window.frame();
    window.check_picture();
}

TEST(Damage, RingFollowsWhetherItsWidthIsGiven) {
    Card card;
    Window &window = card.window;
    card.node->set(Prop::on_click, window.note());
    card.node->set(Prop::focus_offset, px(3));
    card.node->set(Prop::radius, px(3), State::focused);
    card.node->focus();
    window.frame();
    window.check_picture();
    // The same width as before, but now the config asks for it.
    const Value width = card.node->get(Prop::focus_width);
    card.node->set(Prop::focus_width, width);
    window.frame();
    window.check_picture();
    card.node->unset(Prop::focus_width);
    window.frame();
    window.check_picture();
    card.node->set(Prop::focus_width, width, State::hover);
    window.move(30, 25);
    window.frame();
    window.check_picture();
    window.tree.pointer_leave();
    window.frame();
    window.check_picture();
}

TEST(Damage, ScrollbarGoesWithTheLastChild) {
    Window window(60, 60);
    Node *scroll = window.add(Type::scroll);
    scroll->set(Prop::height, px(30));
    Node *child = window.add(Type::box, scroll);
    child->set(Prop::height, px(90));
    scroll->scroll_to(60);
    window.settle();
    EXPECT_FALSE(window.canvas.boxes.empty());
    child->remove();
    window.canvas.boxes.clear();
    window.settle();
    window.check_picture();
    EXPECT_TRUE(window.canvas.boxes.empty());
}

TEST(Damage, ScrollbarMovesWithoutRoomForRows) {
    Window window(60, 60);
    Node *list = window.add(Type::list);
    list->set(Prop::height, px(30));
    list->set(Prop::padding_top, px(30));
    list->set(Prop::count, px(20));
    window.settle();
    ASSERT_EQ(list->child_count(), 0U);
    list->scroll_to(200);
    window.settle();
    window.check_picture();
}

TEST(Damage, ContentThatHidesDuringAFrameIsCleared) {
    Window window(60, 60);
    Node &root = window.tree.root();
    root.set(Prop::background, Value::color({200, 0, 0, 255}));
    window.settle();
    // Under the pointer it hides and moves away, over and over, until the frame ends.
    const auto hide_at = [&](float x) {
        return window.on([x](Node &node, const Event &) {
            node.set(Prop::translate_x, px(x));
            node.set(Prop::visible, Value::boolean(true));
            node.set(Prop::visible, Value::boolean(false));
            return true;
        });
    };
    root.set(Prop::on_enter, hide_at(100));
    root.set(Prop::on_leave, hide_at(0));
    window.move(30, 30);
    window.frame();
    ASSERT_EQ(root.box(), paint::Rect{});
    EXPECT_EQ(window.canvas.at(30, 30).alpha, 0);
}

TEST(Damage, PictureOnePixelTooLargeStaysInside) {
    Window window(200, 100, 2);
    window.pictures.natural = {24, 12};
    Node *image = window.add(Type::image);
    image->set(Prop::align_self, Value::choice(Align::start));
    image->set(Prop::source, Value::text("cat.png"));
    // 47 real pixels for a picture of 48.
    image->set(Prop::width, px(23.5F));
    window.settle();
    ASSERT_EQ(window.canvas.images.back().width, 48);
    window.check_picture();
    image->set(Prop::margin_left, px(40));
    window.frame();
    window.check_picture();
}

TEST(Damage, OldShadowIsRemoved) {
    Card card(1.5F);
    Window &window = card.window;
    const auto shadow = [](float blur) {
        const paint::Shadow one{.x = 2, .blur = blur, .spread = 2, .color = {0, 0, 0, 99}};
        return Value::shadows({&one, 1});
    };
    card.node->set(Prop::shadow, shadow(9));
    window.frame();
    card.node->set(Prop::shadow, shadow(2));
    window.frame();
    window.check_picture();
    card.node->set(Prop::shadow, shadow(9), State::hover);
    window.move(30, 25);
    window.frame();
    window.check_picture();
    window.tree.pointer_leave();
    window.frame();
    window.check_picture();
    card.node->unset(Prop::shadow);
    window.frame();
    window.check_picture();
}

TEST(Damage, OverflowHidesWhatWasOutside) {
    Card card;
    Window &window = card.window;
    Node *child = window.add(Type::box, card.node);
    child->set(Prop::position, Value::choice(Position::absolute));
    child->set(Prop::left, px(-15));
    child->set(Prop::width, px(10));
    child->set(Prop::height, px(10));
    child->set(Prop::background, Value::color({200, 0, 0, 255}));
    window.frame();
    for (const Overflow overflow : {Overflow::hidden, Overflow::visible}) {
        card.node->set(Prop::overflow, Value::choice(overflow));
        window.frame();
        window.check_picture();
    }
}

TEST(Paint, ShadowsDoNotCountForInnerOnes) {
    Card card;
    const paint::Shadow shadow{
        .x = 0, .y = 0, .blur = 8, .spread = 0, .color = {0, 0, 0, 99}, .inside = true};
    card.node->set(Prop::shadow, Value::shadows({&shadow, 1}));
    EXPECT_EQ(areas(card.window.frame()), (Areas{{20, 20, 40, 20}}));
}

TEST(Paint, OnlyElementsInTheDamageAreDrawn) {
    Window window(400, 40);
    Node *row = window.add(Type::row);
    std::vector<Node *> items;
    for (int i = 0; i < 30; ++i) {
        items.push_back(window.add(Type::box, row));
        items.back()->set(Prop::width, px(10));
        items.back()->set(Prop::height, px(10));
        items.back()->set(Prop::background, Value::color({1, 2, 3, 255}));
    }
    window.frame();
    window.canvas.boxes.clear();
    items[7]->set(Prop::background, Value::color({3, 2, 1, 255}));
    window.frame();
    EXPECT_EQ(window.canvas.boxes.size(), 1U);
}

TEST(Paint, GroupsFadeTogether) {
    Card card;
    Window &window = card.window;
    Node *inside = window.add(Type::box, card.node);
    inside->set(Prop::height, px(10));
    inside->set(Prop::background, Value::color({200, 0, 0, 255}));
    card.node->set(Prop::opacity, px(0.5F));
    window.frame();
    // What is behind the inner box does not shine through.
    EXPECT_EQ(window.canvas.at(25, 25), (paint::Color{200, 0, 0, 128}));
    EXPECT_EQ(window.canvas.at(25, 35).alpha, 128);
    window.check_picture();
    card.node->set(Prop::opacity, px(0));
    window.canvas.log.clear();
    window.frame();
    EXPECT_EQ(window.canvas.count("box"), 0);
    // A single text needs no group, which costs memory.
    Node *text = window.add(Type::text);
    text->set(Prop::text, Value::text("abc"));
    text->set(Prop::opacity, px(0.5F));
    window.canvas.log.clear();
    window.frame();
    EXPECT_EQ(window.canvas.count("opacity"), 0);
    EXPECT_EQ(window.canvas.fills.back().alpha, 128);
}

TEST(Paint, RoundCornersNeverOverlap) {
    Card card;
    card.node->set(Prop::radius, px(1000));
    card.window.frame();
    // A pill: half of the height.
    EXPECT_EQ(card.window.canvas.at(21, 21).alpha, 0);
    EXPECT_EQ(card.window.canvas.at(30, 21).alpha, 255);
    EXPECT_EQ(card.window.canvas.at(20, 30).alpha, 255);
}

TEST(Paint, ColorsAreInherited) {
    Window window;
    Node *row = window.add(Type::row);
    row->set(Prop::color, Value::color({9, 8, 7, 255}));
    Node *text = window.add(Type::text, row);
    text->set(Prop::text, Value::text("a"));
    Node *other = window.add(Type::text, row);
    other->set(Prop::text, Value::text("b"));
    other->set(Prop::color, Value::color({1, 1, 1, 255}));
    window.frame();
    EXPECT_EQ(window.canvas.fills, (std::vector<paint::Color>{{9, 8, 7, 255}, {1, 1, 1, 255}}));
    window.canvas.fills.clear();
    row->set(Prop::color, Value::color({5, 5, 5, 255}), State::hover);
    window.move(1, 1);
    window.frame();
    EXPECT_EQ(window.canvas.fills.front(), (paint::Color{5, 5, 5, 255}));
    window.check_picture();
}

TEST(Paint, MetersShowTheirValue) {
    Window window(100, 100);
    Node *bar = window.add(Type::progress);
    bar->set(Prop::thickness, px(4));
    bar->set(Prop::value, px(25));
    bar->set(Prop::fill_color, Value::color({250, 0, 0, 255}));
    window.frame();
    const auto y = static_cast<int>(bar->box().y + bar->box().height / 2);
    EXPECT_EQ(window.canvas.at(20, y), (paint::Color{250, 0, 0, 255}));
    EXPECT_NE(window.canvas.at(30, y), (paint::Color{250, 0, 0, 255}));
    Node *ring = window.add(Type::ring);
    ring->set(Prop::value, px(50));
    window.frame();
    EXPECT_NEAR(window.canvas.sweeps.back(), 180, 1e-3);
    for (const float value : {-1e9F, 1e9F, 0.F}) {
        bar->set(Prop::value, px(value));
        ring->set(Prop::value, px(value));
        ring->set(Prop::max, px(value));
        window.frame();
        window.check_picture();
    }
}

TEST(Paint, GraphsTakeAnyPoints) {
    Window window(100, 100);
    Node *graph = window.add(Type::graph);
    graph->set(Prop::height, px(50));
    graph->set(Prop::fill_color, Value::color({250, 0, 0, 100}));
    window.frame();
    for (const std::vector<float> &points :
         {std::vector<float>{}, {5}, {1, 2}, {-1e9F, 1e9F, 3}, std::vector<float>(5000, 7.F)}) {
        graph->set(Prop::points, Value::numbers(points));
        window.frame();
        window.check_picture();
    }
    EXPECT_FALSE(graph->set(Prop::points, Value::numbers(std::vector<float>{1, NAN})));
}

TEST(Paint, IconsAskForTheirSizeAndTakeTheTextColor) {
    Window window(100, 100, 1.5F);
    window.pictures.single = true;
    Node *icon = window.add(Type::icon);
    icon->set(Prop::name, Value::text("firefox"));
    icon->set(Prop::size, px(24));
    icon->set(Prop::color, Value::color({1, 2, 3, 255}));
    window.frame();
    ASSERT_EQ(window.pictures.requests.size(), 1U);
    EXPECT_EQ(window.pictures.requests[0].source, "firefox");
    EXPECT_EQ(window.pictures.requests[0].width, 24);
    ASSERT_EQ(window.canvas.images.size(), 1U);
    EXPECT_EQ(window.canvas.images[0], (paint::Rect{0, 0, 36, 36}));
    EXPECT_EQ(window.canvas.at(5, 5), (paint::Color{1, 2, 3, 255}));
    // Drawing again does not ask again.
    icon->set(Prop::opacity, px(0.5F));
    window.frame();
    EXPECT_EQ(window.pictures.requests.size(), 1U);
}

TEST(Paint, TheOldIconStaysUntilTheNewOneIsThere) {
    Window window(100, 100);
    Node *icon = window.add(Type::icon);
    icon->set(Prop::name, Value::text("one"));
    window.frame();
    window.pictures.ready = false;
    icon->set(Prop::name, Value::text("two"));
    window.frame();
    window.check_picture();
    EXPECT_EQ(window.canvas.at(5, 5).red, 1);
    window.pictures.last->ready = true;
    window.context.picture_changed(window.pictures.requests.back().element);
    window.frame();
    EXPECT_EQ(window.canvas.at(5, 5).red, 2);
    // One that does not exist takes the old one away, but not one that only changed.
    icon->set(Prop::name, Value::text("three"));
    window.frame();
    window.context.picture_changed(window.pictures.requests.back().element);
    window.frame();
    EXPECT_EQ(window.canvas.at(5, 5).red, 2);
    window.pictures.last->gone = true;
    window.context.picture_changed(window.pictures.requests.back().element);
    window.frame();
    EXPECT_EQ(window.canvas.at(5, 5).alpha, 0);
    icon->set(Prop::name, Value::text(""));
    window.frame();
    // Reports about elements that are gone are ignored.
    const Handle gone = icon->handle();
    icon->remove();
    window.context.picture_changed(gone);
    window.context.picture_changed({});
    window.frame();
    window.check_picture();
}

TEST(Paint, PicturesTakeTheirNaturalSize) {
    Window window(200, 200);
    Node *row = window.add(Type::row);
    row->set(Prop::align, Value::choice(Align::start));
    Node *image = window.add(Type::image, row);
    image->set(Prop::source, Value::text("/a.png"));
    window.frame();
    EXPECT_EQ(image->box(), (paint::Rect{0, 0, 40, 20}));
    image->set(Prop::width, px(100));
    window.frame();
    EXPECT_EQ(image->box(), (paint::Rect{0, 0, 100, 50}));
    window.check_picture();
    // The size is known later if it loads later.
    window.pictures.ready = false;
    Node *late = window.add(Type::image, row);
    late->set(Prop::source, Value::text("/b.png"));
    window.frame();
    EXPECT_EQ(late->box().width, 0);
    window.pictures.last->ready = true;
    window.context.picture_changed(late->handle());
    window.frame();
    EXPECT_EQ(late->box(), (paint::Rect{100, 0, 40, 20}));
    window.settle();
    window.check_picture();
}

TEST(Paint, CoverFillsAndIsCutOff) {
    Window window(200, 200);
    Node *image = window.add(Type::image);
    image->set(Prop::source, Value::text("/a.png"));
    image->set(Prop::width, px(50));
    image->set(Prop::height, px(50));
    image->set(Prop::fit, Value::choice(Fit::cover));
    window.frame();
    window.check_picture();
    EXPECT_EQ(window.canvas.at(49, 49).alpha, 255);
    EXPECT_EQ(window.canvas.at(51, 25).alpha, 0);
}

TEST(Paint, BordersHaveTheColorOfTheText) {
    for (const Type type : {Type::row, Type::box, Type::button}) {
        Window window;
        Node *node = window.add(type);
        node->set(Prop::height, px(40));
        node->set(Prop::border_width, px(4));
        node->set(Prop::color, Value::color({0, 0, 255, 255}));
        node->set(Prop::color, Value::color({255, 0, 0, 255}), State::hover);
        window.frame();
        EXPECT_EQ(window.canvas.at(1, 1).red, 0);
        window.move(20, 20);
        ASSERT_TRUE(window.frame_wanted);
        window.frame();
        EXPECT_EQ(window.canvas.at(1, 1).red, 255) << name(type);
        window.check_picture();
    }
}

TEST(Paint, BordersAndFocusRing) {
    Card card(1.25F);
    Window &window = card.window;
    card.node->set(Prop::border_width, Value::edges({0, 1, 2, 0.2F}));
    card.node->set(Prop::border_color, Value::color({9, 9, 9, 255}));
    card.node->set(Prop::on_click, window.note());
    window.frame();
    // One pixel is the least, and 2.5 pixels become 2.
    EXPECT_EQ(window.canvas.borders.back().width, (paint::Edges{0, 1, 2, 1}));
    window.canvas.borders.clear();
    card.node->focus();
    window.frame();
    EXPECT_EQ(window.canvas.borders.size(), 2U);
    window.canvas.borders.clear();
    // Not if the config says how it looks.
    card.node->set(Prop::border_color, Value::color({1, 1, 1, 255}), State::focused);
    window.frame();
    EXPECT_EQ(window.canvas.borders.size(), 1U);
    window.check_picture();
}

TEST(Damage, KnobStaysInsideOfNarrowSlider) {
    Window window(60, 30);
    Node *slider = window.add(Type::slider);
    slider->set(Prop::width, px(4));
    slider->set(Prop::height, px(20));
    slider->set(Prop::align_self, Value::choice(Align::start));
    slider->set(Prop::value, px(50));
    window.settle();
    slider->set(Prop::knob_color, Value::color({255, 0, 0, 255}));
    window.frame();
    window.check_picture();
}

TEST(Damage, HugeShadowsReachEverywhere) {
    Window window(60, 30);
    Node *box = window.add(Type::box);
    box->set(Prop::height, px(5));
    window.settle();
    for (const paint::Shadow &shadow :
         {paint::Shadow{.spread = 1e30F, .color = {255, 0, 0, 255}},
          paint::Shadow{.y = -1e30F, .spread = 1e30F, .color = {0, 255, 0, 255}},
          paint::Shadow{.blur = 1e30F, .color = {0, 0, 255, 255}}}) {
        box->set(Prop::shadow, Value::shadows({&shadow, 1}));
        window.frame();
        window.check_picture();
    }
}

// With real fonts and pixels: only what was damaged is drawn again, and only the
// lines and letters in it.
class RealWindow final : public Host {
  public:
    RealWindow(text::Engine &text, int width, int height, float scale)
        : context_(text, nullptr), tree(context_, *this), width_(width), height_(height),
          pixels_(static_cast<std::size_t>(width) * static_cast<std::size_t>(height)) {
        tree.resize(width, height, scale);
        tree.show();
    }
    Node *add(Type type, Node *parent = nullptr) {
        return (parent != nullptr ? *parent : tree.root()).append(context_.create(type));
    }
    // Whether drawing the damage led to the same picture as drawing everything.
    bool frame() {
        const Damage &damage = tree.update(now_ += 16ms);
        draw(pixels_, damage.areas());
        std::vector<std::uint32_t> fresh(pixels_.size());
        const paint::Area all{0, 0, width_, height_};
        draw(fresh, {&all, 1});
        if (fresh != pixels_) {
            return false;
        }
        // Any other part may be drawn again as well.
        for (int y = ++frames_ % 5; y < height_; y += 5) {
            const paint::Area strip{y, y, width_ / 2, 2};
            draw(fresh, {&strip, 1});
        }
        return fresh == pixels_;
    }
    void request_frame() override {}
    void wake_at(std::optional<Time> /*time*/) override {}
    bool handle(Node & /*node*/, std::uint32_t /*callback*/, const Event & /*event*/) override {
        return false;
    }

  private:
    void draw(std::vector<std::uint32_t> &pixels, std::span<const paint::Area> damage) {
        raster_.begin({pixels.data(), width_, height_, width_}, damage);
        tree.paint(raster_, damage);
        raster_.end();
    }

    int frames_ = 0;
    Context context_;
    Time now_ = Time() + 1000s;
    paint::Raster raster_;

  public:
    Tree tree;

  private:
    int width_, height_;
    std::vector<std::uint32_t> pixels_;
};

// Rounded to whole pixels, content must still end where its element does.
TEST(Damage, MetersStayInsideWithHalfPixelsOfPadding) {
    FakeText text;
    for (const Prop side :
         {Prop::padding_top, Prop::padding_right, Prop::padding_bottom, Prop::padding_left}) {
        for (const Type type : {Type::progress, Type::slider, Type::ring}) {
            for (const bool vertical : {false, true}) {
                SCOPED_TRACE(std::string(info(side).name) + " of " + std::string(name(type)) +
                             (vertical ? ", vertical" : ""));
                RealWindow window(text, 60, 60, 1);
                Node *node = window.add(type);
                node->set(Prop::position, Value::choice(Position::absolute));
                node->set(Prop::left, px(10));
                node->set(Prop::top, px(10));
                node->set(Prop::width, px(20));
                node->set(Prop::height, px(20));
                node->set(Prop::vertical, Value::boolean(vertical));
                node->set(Prop::thickness, px(type == Type::ring ? 4 : 20));
                node->set(Prop::track_color, Value::color({0, 0, 255, 255}));
                node->set(Prop::value, px(100));
                node->set(side, px(2.5F));
                EXPECT_TRUE(window.frame());
                node->remove();
                EXPECT_TRUE(window.frame());
            }
        }
    }
}

TEST(Damage, ScrollbarStaysInside) {
    FakeText text;
    RealWindow window(text, 60, 60, 1);
    Node *scroll = window.add(Type::scroll);
    scroll->set(Prop::width, px(20));
    scroll->set(Prop::height, px(21));
    scroll->set(Prop::scrollbar_margin, px(0));
    scroll->set(Prop::scrollbar_min_length, px(0));
    window.add(Type::box, scroll)->set(Prop::height, px(42));
    EXPECT_TRUE(window.frame());
    // At the end, 10.5 pixels of scrollbar come after 10.5 pixels of nothing.
    scroll->scroll_to(21);
    EXPECT_TRUE(window.frame());
    scroll->remove();
    EXPECT_TRUE(window.frame());
}

TEST(Paint, RealTextLooksTheSameWhenItScrolls) {
    const auto text = text::Engine::create();
    ASSERT_TRUE(text) << text.error().message;
    const paint::Shadow shadow{.x = 2, .y = 3, .blur = 6, .spread = 1, .color = {0, 0, 0, 200}};
    for (const float scale : {1.0F, 1.25F, 3.7F}) {
        RealWindow window(**text, 420, 300, scale);
        Node *area = window.add(Type::scroll);
        area->set(Prop::height, px(70));
        area->set(Prop::width, px(100));
        std::vector<Node *> items;
        for (int i = 0; i < 6; ++i) {
            Node *card = window.add(Type::box, area);
            card->set(Prop::background, Value::color({40, 60, 90, 255}));
            card->set(Prop::shadow, Value::shadows({&shadow, 1}));
            card->set(Prop::margin, px(3));
            card->set(Prop::opacity, px(i % 3 == 1 ? 0.5F : 1));
            items.push_back(window.add(Type::text, card));
            items.back()->set(Prop::text,
                              Value::text("fjord שלום 漢字 😀 z̀́̂̃ and enough words for a few lines"));
            items.back()->set(Prop::wrap, Value::boolean(true));
            items.back()->set(Prop::italic, Value::boolean(i % 2 == 0));
            items.back()->set(Prop::underline, Value::boolean(i % 2 == 0));
            items.back()->set(Prop::line_height, px(i == 3 ? 0.5F : 0));
        }
        ASSERT_TRUE(window.frame());
        for (int i = 0; i < 40; ++i) {
            area->scroll_to(i * 37 % 200 + 0.3);
            if (i % 4 == 0) {
                items[static_cast<std::size_t>(i / 4 % 6)]->set(
                    Prop::color, Value::color({200, static_cast<std::uint8_t>(i), 80, 255}));
            }
            if (i % 7 == 0) {
                items[static_cast<std::size_t>(i % 6)]->set(Prop::text,
                                                            Value::text("\tÅj other text, باي"));
            }
            ASSERT_TRUE(window.frame()) << "scale " << scale << ", frame " << i;
        }
    }
}

TEST(Damage, PartsOfRealTextLeaveNothingBehind) {
    const auto engine = text::Engine::create();
    ASSERT_TRUE(engine) << engine.error().message;
    for (const float scale : {1.0F, 1.25F, 1.5F}) {
        for (const float padding : {2.0F, 2.5F, 5.0F}) {
            SCOPED_TRACE("scale " + std::to_string(scale) + ", padding " + std::to_string(padding));
            RealWindow window(**engine, 200, 120, scale);
            Node *text = window.add(Type::text);
            text->set(Prop::align_self, Value::choice(Align::start));
            text->set(Prop::wrap, Value::boolean(true));
            text->set(Prop::max_width, px(90));
            text->set(Prop::padding, px(padding));
            StyledPart part;
            part.begin = 4;
            part.end = 13;
            for (int look = 0; look < 6; ++look) {
                part.background =
                    look % 2 == 0 ? std::optional(paint::Color{90, 0, 0, 255}) : std::nullopt;
                part.italic = look % 3 == 0;
                part.size = look > 3 ? std::optional(22.F) : std::nullopt;
                text->set(Prop::text, Value::parts("one fjord two three four", {&part, 1}));
                EXPECT_TRUE(window.frame()) << "look " << look;
            }
            text->remove();
            EXPECT_TRUE(window.frame());
        }
    }
}

} // namespace
} // namespace minnow::ui
