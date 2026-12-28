#include "support.hpp"

#include <gtest/gtest.h>

#include <array>
#include <limits>

// Texts with parts that have a style of their own. Letters are half as wide as the size
// of the text, so with a size of 20, the first letter ends at 10 and a line at 25.
namespace minnow::ui {
namespace {

using namespace test;

constexpr paint::Color red{255, 0, 0, 255}, green{0, 255, 0, 255}, blue{0, 0, 255, 255};

StyledPart piece(std::uint32_t begin, std::uint32_t end) {
    StyledPart part;
    part.begin = begin;
    part.end = end;
    return part;
}
StyledPart link(std::uint32_t begin, std::uint32_t end, std::string_view to) {
    StyledPart part = piece(begin, end);
    part.link = to;
    return part;
}

Node *add_text(Window &window, const Value &text, Node *parent = nullptr) {
    Node *node = window.add(Type::text, parent);
    node->set(Prop::size, px(20));
    node->set(Prop::align_self, Value::choice(Align::start));
    node->set(Prop::text, text);
    return node;
}

// Notes which link was clicked.
Value note_link(Window &window) {
    return window.on([&window](Node &, const Event &event) {
        window.log.push_back(std::string(info(event.handler).name) + " " + std::string(event.text));
        return true;
    });
}

// The number of a handler that notes this name.
std::uint32_t note_name(Window &window, const char *name) {
    return window
        .on([&window, name](Node &, const Event &) {
            window.log.emplace_back(name);
            return true;
        })
        .index();
}

TEST(Parts, ValueKeepsThemInItsOwnMemory) {
    std::string text = "one two";
    std::string word = "Some Font";
    auto part = link(4, 7, word);
    part.font = word;
    part.weight = 700;
    const Value value = Value::parts(text, {&part, 1});
    text.assign(7, 'x');
    word.assign(9, 'x');
    EXPECT_EQ(value.text(), "one two");
    ASSERT_EQ(value.parts().size(), 1U);
    EXPECT_EQ(value.parts()[0].font, "Some Font");
    EXPECT_EQ(value.parts()[0].link, "Some Font");
    EXPECT_EQ(value.parts()[0].weight, 700);
    EXPECT_FALSE(value.parts()[0].size);
}

TEST(Parts, ValueComparesByContent) {
    auto part = link(0, 1, "a");
    const Value first = Value::parts("xy", {&part, 1});
    EXPECT_EQ(first, Value::parts(std::string("xy"), {&part, 1}));
    EXPECT_FALSE(first == Value::parts("xz", {&part, 1}));
    EXPECT_FALSE(first == Value::text("xy"));
    part.italic = false; // not the same as saying nothing
    EXPECT_FALSE(first == Value::parts("xy", {&part, 1}));
}

TEST(Parts, ValueTakesAnything) {
    EXPECT_EQ(Value::parts("plain", {}).kind(), Value::Kind::text);
    std::array parts{piece(3, 900), piece(1, 2), piece(4000000000, 5)};
    parts[0].size = 1e9F;
    parts[0].weight = std::numeric_limits<float>::quiet_NaN();
    parts[0].letter_spacing = -std::numeric_limits<float>::infinity();
    parts[0].cursor = 200;
    const Value value = Value::parts("hello", parts);
    const auto kept = value.parts();
    ASSERT_EQ(kept.size(), 3U);
    std::uint32_t before = 0;
    for (const auto &part : kept) {
        EXPECT_LE(before, part.begin);
        EXPECT_LE(part.begin, part.end);
        EXPECT_LE(part.end, 5U);
        before = part.end;
    }
    EXPECT_EQ(kept[0].size, 1000);
    EXPECT_FALSE(kept[0].weight);
    EXPECT_FALSE(kept[0].letter_spacing);
    EXPECT_FALSE(kept[0].cursor);
}

TEST(Parts, StylesAreOnTopOfEachOther) {
    Window window(400, 100, 2);
    std::array parts{piece(0, 1), link(1, 2, "x"), link(2, 3, "y")};
    parts[0].size = 30;
    parts[0].letter_spacing = 1;
    parts[0].background = blue;
    parts[2].underline = false;
    parts[2].color = green;
    Node *text = add_text(window, Value::parts("abc", parts));
    text->set(Prop::weight, px(500));
    text->set(Prop::strikethrough, Value::boolean(true));
    auto look = piece(0, 0);
    look.color = red;
    look.underline = true;
    look.italic = true;
    // Those of links come from the elements around it, like colors.
    window.tree.root().set(Prop::link_style, Value::parts("", {&look, 1}));
    window.frame();
    const auto &spans = window.text.last_spans;
    ASSERT_EQ(spans.size(), 3U);
    EXPECT_EQ(spans[0].style.size, 60);
    EXPECT_EQ(spans[0].style.letter_spacing, 2);
    EXPECT_EQ(spans[0].background, blue);
    EXPECT_FALSE(spans[0].has_color);
    EXPECT_FALSE(spans[0].style.underline);
    EXPECT_EQ(spans[1].style.size, 40);
    EXPECT_EQ(spans[1].color, red);
    EXPECT_TRUE(spans[1].style.underline);
    EXPECT_TRUE(spans[1].style.italic);
    EXPECT_EQ(spans[2].color, green);
    EXPECT_FALSE(spans[2].style.underline);
    EXPECT_TRUE(spans[2].style.italic);
    for (const auto &span : spans) {
        EXPECT_EQ(span.style.weight, 500);
        EXPECT_TRUE(span.style.strikethrough);
    }
}

TEST(Parts, PlainTextsHaveNoSpans) {
    Window window;
    add_text(window, Value::text("abc"));
    window.frame();
    EXPECT_TRUE(window.text.last_spans.empty());
}

TEST(Parts, EntriesTakeNone) {
    Window window;
    Node *entry = window.add(Type::entry);
    const auto part = piece(0, 1);
    EXPECT_FALSE(entry->set(Prop::text, Value::parts("abc", {&part, 1})));
    EXPECT_EQ(entry->text(), "");
}

TEST(Parts, AreDrawnEvenIfTheTextCannotBeSeen) {
    Window window;
    auto part = piece(1, 2);
    part.color = red;
    Node *text = add_text(window, Value::parts("aaa", {&part, 1}));
    text->set(Prop::color, Value::color({0, 0, 0, 0}));
    window.frame();
    EXPECT_EQ(window.canvas.at(5, 15).alpha, 0);
    EXPECT_EQ(window.canvas.at(15, 15), red);
}

TEST(Parts, FadeTogetherWithTheText) {
    Window window;
    auto part = piece(1, 2);
    part.color = red;
    Node *text = add_text(window, Value::parts("aaa", {&part, 1}));
    text->set(Prop::color, Value::color(green));
    text->set(Prop::opacity, px(0.5F));
    window.frame();
    EXPECT_EQ(window.canvas.at(5, 15), (paint::Color{0, 255, 0, 128}));
    EXPECT_EQ(window.canvas.at(15, 15), (paint::Color{255, 0, 0, 128}));
}

TEST(Parts, ClicksGoToTheirPart) {
    Window window;
    // Two links, one over two lines, and a part with a handler of its own.
    std::array parts{link(1, 3, "first"), link(3, 4, "second"), link(5, 6, "third")};
    parts[2].on_click = window.note().index();
    Node *text = add_text(window, Value::parts("abcdef", parts));
    text->set(Prop::id, Value::text("text"));
    text->set(Prop::width, px(20));
    text->set(Prop::wrap, Value::choice(Wrap::anywhere));
    window.frame();
    window.click(15, 10);
    EXPECT_EQ(window.take_log(), ""); // nobody wants links
    text->set(Prop::on_link, note_link(window));
    window.frame();
    window.click(15, 10); // b
    window.click(5, 35);  // c, on the next line
    window.click(15, 35); // d
    window.click(5, 60);  // e has nothing
    window.click(15, 60); // f, whose handler counts more than on_link
    EXPECT_EQ(window.take_log(), "on_link first, on_link first, on_link second, on_click text");
    window.click(15, 10, Button::right);
    EXPECT_EQ(window.take_log(), "");
}

TEST(Parts, OthersGetTheClicksNextToThem) {
    Window window;
    Node *button = window.add(Type::button);
    button->set(Prop::id, Value::text("button"));
    button->set(Prop::on_click, window.note());
    const auto part = link(1, 2, "there");
    Node *text = add_text(window, Value::parts("abc", {&part, 1}), button);
    text->set(Prop::on_link, note_link(window));
    window.frame();
    const float left = text->box().x;
    window.click(left + 5, 10);
    EXPECT_EQ(window.take_log(), "on_click button");
    window.click(left + 15, 10);
    EXPECT_EQ(window.take_log(), "on_link there");
    // The handler of the text itself is one of the others.
    text->set(Prop::id, Value::text("text"));
    text->set(Prop::on_click, window.note());
    window.click(left + 5, 10);
    window.click(left + 15, 10);
    EXPECT_EQ(window.take_log(), "on_click text, on_link there");
}

TEST(Parts, AClickEndsWhereItBegan) {
    Window window;
    const std::array parts{link(0, 1, "a"), link(2, 3, "c")};
    Node *text = add_text(window, Value::parts("abc", parts));
    text->set(Prop::id, Value::text("text"));
    text->set(Prop::on_link, note_link(window));
    text->set(Prop::on_click, window.note());
    window.frame();
    window.move(5, 10);
    window.button(true);
    window.move(25, 10);
    window.button(false);
    window.move(5, 10);
    window.button(true);
    window.move(15, 10);
    window.button(false);
    EXPECT_EQ(window.take_log(), "");
    text->set(Prop::enabled, Value::boolean(false));
    window.frame();
    window.click(5, 10);
    EXPECT_EQ(window.take_log(), "");
}

TEST(Parts, PartsWithTheSameLettersAreNotTheSame) {
    Window window;
    std::array parts{piece(0, 1), piece(2, 3)};
    for (const char *name : {"first", "second"}) {
        parts[name == std::string_view("second") ? 1 : 0].on_click = note_name(window, name);
    }
    add_text(window, Value::parts("x x", parts));
    window.frame();
    window.move(5, 10);
    window.button(true);
    window.move(25, 10);
    window.button(false);
    EXPECT_EQ(window.take_log(), "");
    window.click(25, 10);
    EXPECT_EQ(window.take_log(), "second");
}

TEST(Parts, ALinkWithABoldWordIsOneLink) {
    Window window;
    std::array parts{link(0, 2, "there"), link(2, 4, "there")};
    parts[1].weight = 700;
    Node *text = add_text(window, Value::parts("abcd", parts));
    text->set(Prop::on_link, note_link(window));
    window.frame();
    window.move(15, 10);
    window.button(true);
    window.move(25, 10);
    window.button(false);
    EXPECT_EQ(window.take_log(), "on_link there");
    // So are the pieces of a part with a handler.
    parts[0].link = parts[1].link = {};
    parts[0].on_click = parts[1].on_click = note_name(window, "clicked");
    text->set(Prop::text, Value::parts("abcd", parts));
    window.frame();
    window.move(15, 10);
    window.button(true);
    window.move(25, 10);
    window.button(false);
    EXPECT_EQ(window.take_log(), "clicked");
}

TEST(Parts, HandlersMayBeReplacedDuringAClick) {
    Window window;
    auto part = piece(0, 2);
    const auto replace = [&](Node &node, const char *name) {
        part.on_click = note_name(window, name);
        node.set(Prop::text, Value::parts("ab", {&part, 1}));
    };
    Node *text = add_text(window, {});
    replace(*text, "old");
    window.frame();
    window.move(5, 10);
    window.button(true);
    replace(*text, "new");
    window.button(false);
    EXPECT_EQ(window.take_log(), "new");
}

TEST(Parts, TheTextMayChangeDuringAClick) {
    Window window;
    auto part = link(0, 2, "good");
    Node *text = add_text(window, Value::parts("ab", {&part, 1}));
    text->set(Prop::on_link, note_link(window));
    window.frame();
    // Another link in the same place must not open.
    window.move(5, 10);
    window.button(true);
    part.link = "bad";
    text->set(Prop::text, Value::parts("ab", {&part, 1}));
    window.frame();
    window.button(false);
    EXPECT_EQ(window.take_log(), "");
    // The same link still does, although there is more after it.
    window.button(true);
    text->set(Prop::text, Value::parts("ab 12:01", {&part, 1}));
    window.frame();
    window.button(false);
    EXPECT_EQ(window.take_log(), "on_link bad");
    // Before the next frame, nobody knows what is there.
    window.button(true);
    text->set(Prop::text, Value::parts("ab 12:02", {&part, 1}));
    window.button(false);
    window.button(true);
    text->set(Prop::text, Value::text("a"));
    window.button(false);
    window.frame();
    window.click(5, 10);
    EXPECT_EQ(window.take_log(), "");
}

TEST(Parts, HandlersMayDestroyAnything) {
    for (int what = 0; what < 4; ++what) {
        Window window;
        auto part = link(0, 2, "a long address that is not kept in place");
        std::string seen;
        Node *text = add_text(window, {});
        const Value handler = window.on([&](Node &node, const Event &event) {
            if (what == 0) {
                node.remove();
            } else if (what == 1) {
                node.set(Prop::text, Value::text("other"));
            } else if (what == 2) {
                window.tree.hide();
                node.set(Prop::text, {});
            } else {
                node.unset(Prop::on_link);
                node.unset(Prop::text);
            }
            seen = event.text;
            return true;
        });
        text->set(Prop::text, Value::parts("ab", {&part, 1}));
        text->set(Prop::on_link, handler);
        window.frame();
        window.click(5, 10);
        EXPECT_EQ(seen, part.link);
        part.on_click = handler.index();
        if (what == 1) {
            text->set(Prop::text, Value::parts("ab", {&part, 1}));
            window.frame();
            window.click(5, 10);
            EXPECT_EQ(text->text(), "other");
        }
        window.hide();
    }
}

TEST(Parts, CursorFollowsTheParts) {
    Window window;
    std::array parts{piece(0, 1), link(1, 2, "x"), piece(2, 3)};
    parts[0].cursor = static_cast<std::uint8_t>(Cursor::help);
    parts[2].on_click = window.note().index();
    Node *text = add_text(window, Value::parts("abcd", parts));
    window.frame();
    window.move(5, 10);
    EXPECT_EQ(window.cursor, Cursor::help);
    window.move(15, 10);
    EXPECT_EQ(window.cursor, Cursor::default_); // no handler for links
    window.move(25, 10);
    EXPECT_EQ(window.cursor, Cursor::pointer);
    window.move(35, 10);
    EXPECT_EQ(window.cursor, Cursor::default_);
    text->set(Prop::on_link, note_link(window));
    text->set(Prop::cursor, Value::choice(Cursor::text));
    window.move(15, 10);
    EXPECT_EQ(window.cursor, Cursor::pointer);
    window.move(35, 10);
    EXPECT_EQ(window.cursor, Cursor::text);
    auto look = piece(0, 0);
    look.cursor = static_cast<std::uint8_t>(Cursor::alias);
    text->set(Prop::link_style, Value::parts("", {&look, 1}));
    window.frame();
    window.move(15, 10);
    EXPECT_EQ(window.cursor, Cursor::alias);
    // It also follows a text that changes under a pointer that rests.
    text->set(Prop::text, Value::text("abcd"));
    window.frame();
    EXPECT_EQ(window.cursor, Cursor::text);
    text->set(Prop::text, Value::parts("abcd", parts));
    window.frame();
    EXPECT_EQ(window.cursor, Cursor::alias);
}

TEST(Parts, NewHandlersAreNotDrawn) {
    Window window;
    auto part = piece(0, 2);
    part.on_click = window.note().index();
    Node *text = add_text(window, Value::parts("ab", {&part, 1}));
    window.settle();
    const int before = window.text.layouts;
    part.on_click = window
                        .on([&](Node &, const Event &) {
                            window.log.emplace_back("new");
                            return true;
                        })
                        .index();
    text->set(Prop::text, Value::parts("ab", {&part, 1}));
    EXPECT_TRUE(window.frame().areas().empty());
    EXPECT_EQ(window.text.layouts, before);
    window.click(5, 10);
    EXPECT_EQ(window.take_log(), "new");
    // Anything else is.
    part.color = red;
    text->set(Prop::text, Value::parts("ab", {&part, 1}));
    EXPECT_FALSE(window.frame().areas().empty());
}

TEST(Parts, TouchClicksThemToo) {
    Window window;
    const auto part = link(0, 1, "there");
    Node *text = add_text(window, Value::parts("ab", {&part, 1}));
    text->set(Prop::on_link, note_link(window));
    window.frame();
    window.tree.touch_down(1, {5, 10}, window.now);
    window.tree.touch_up(1, window.now);
    EXPECT_EQ(window.take_log(), "on_link there");
    EXPECT_EQ(window.cursor, Cursor::default_);
}

// Such paddings are common at scales like 1.25. The element gets a whole pixel less
// than the layout gave it, but the text still has the room it was measured with.
TEST(Parts, HalfPixelsOfPaddingChangeNothing) {
    Window window;
    auto part = link(3, 5, "there");
    Node *text = add_text(window, Value::parts("ab cd", {&part, 1}));
    text->set(Prop::wrap, Value::choice(Wrap::word));
    text->set(Prop::margin_left, px(0.5F));
    text->set(Prop::padding_left, px(2.5F));
    text->set(Prop::on_link, note_link(window));
    window.frame();
    ASSERT_EQ(text->box(), (paint::Rect{1, 0, 52, 25}));
    // All on one line, which begins at 4. So the link is from 34 to the end.
    window.click(33, 10);
    EXPECT_EQ(window.take_log(), "");
    EXPECT_EQ(window.cursor, Cursor::default_);
    window.click(35, 10);
    window.click(52, 10);
    EXPECT_EQ(window.take_log(), "on_link there, on_link there");
    EXPECT_EQ(window.cursor, Cursor::pointer);
    window.check_picture();
    // Only the text is drawn again when a part looks different.
    part.color = red;
    text->set(Prop::text, Value::parts("ab cd", {&part, 1}));
    const auto areas = window.frame().areas();
    ASSERT_EQ(areas.size(), 1U);
    EXPECT_EQ(areas[0], (paint::Area{1, 0, 52, 25}));
    EXPECT_EQ(window.canvas.at(40, 15), red);
    window.check_picture();
}

} // namespace
} // namespace minnow::ui
