#include "support.hpp"

#include <gtest/gtest.h>

#include <cstdlib>
#include <limits>

namespace minnow::ui {
namespace {

using namespace test;

// Reads JSON strictly, and returns whether all of it is right.
class Json {
  public:
    explicit Json(std::string_view text) : text_(text) {}
    bool valid() { return value() && at_ == text_.size(); }

  private:
    bool take(char expected) {
        if (at_ < text_.size() && text_[at_] == expected) {
            ++at_;
            return true;
        }
        return false;
    }
    bool word(std::string_view expected) {
        const bool here = text_.substr(at_).starts_with(expected);
        at_ += here ? expected.size() : 0;
        return here;
    }
    bool string() {
        if (!take('"')) {
            return false;
        }
        while (at_ < text_.size() && text_[at_] != '"') {
            const text::Decoded decoded = text::decode(text_, at_);
            if (decoded.character < 0x20 ||
                (decoded.character == 0xfffd && text_.substr(at_, 3) != "\ufffd")) {
                return false;
            }
            if (decoded.character == '\\') {
                ++at_;
                if (take('u')) {
                    at_ += 4;
                } else if (!take('n') && !take('"') && !take('\\')) {
                    return false;
                }
                continue;
            }
            at_ += decoded.length;
        }
        return take('"');
    }
    bool number() {
        const std::size_t begin = at_;
        take('-');
        while (at_ < text_.size() && (std::isdigit(static_cast<unsigned char>(text_[at_])) != 0 ||
                                      std::string_view(".e+-").contains(text_[at_]))) {
            ++at_;
        }
        return at_ != begin && std::isdigit(static_cast<unsigned char>(text_[at_ - 1])) != 0;
    }
    bool value() {
        if (take('{')) {
            do {
                if (!string() || !take(':') || !value()) {
                    return false;
                }
            } while (take(','));
            return take('}');
        }
        if (take('[')) {
            do {
                if (!value()) {
                    return false;
                }
            } while (take(','));
            return take(']');
        }
        return word("true") || word("false") ||
               (at_ < text_.size() && text_[at_] == '"' ? string() : number());
    }
    std::string_view text_;
    std::size_t at_ = 0;
};

TEST(Tree, HandlesFindOnlyLivingElements) {
    Window window;
    Node *a = window.add(Type::box);
    Node *b = window.add(Type::text, a);
    const Handle outer = a->handle();
    const Handle inner = b->handle();
    EXPECT_EQ(window.context.find(outer), a);
    a->remove();
    EXPECT_EQ(window.context.find(outer), nullptr);
    EXPECT_EQ(window.context.find(inner), nullptr);
    // The places are used again, but old handles still find nothing.
    for (int i = 0; i < 10; ++i) {
        window.add(Type::box);
    }
    EXPECT_EQ(window.context.find(outer), nullptr);
    EXPECT_EQ(window.context.find(inner), nullptr);
    EXPECT_EQ(window.context.find({}), nullptr);
    EXPECT_EQ(window.context.find({12345, 1}), nullptr);
    window.tree.root().remove(); // does nothing
    EXPECT_EQ(window.context.node_count(), 11U);
}

TEST(Tree, ChildrenKeepTheirOrder) {
    Window window;
    Node *row = window.add(Type::row);
    std::vector<Node *> nodes;
    for (int i = 0; i < 4; ++i) {
        nodes.push_back(window.add(Type::box, row));
        nodes.back()->set(Prop::width, px(10));
    }
    window.frame();
    nodes[3]->move_to(0);
    nodes[0]->move_to(99);
    window.frame();
    EXPECT_EQ(row->child(0), nodes[3]);
    EXPECT_EQ(row->child(3), nodes[0]);
    EXPECT_EQ(row->child(4), nullptr);
    EXPECT_EQ(nodes[0]->box().x, 30);
    EXPECT_EQ(nodes[3]->box().x, 0);
    // Leaves and wrong places.
    Node *text = window.add(Type::text);
    EXPECT_EQ(text->append(window.context.create(Type::box)), nullptr);
    EXPECT_EQ(row->insert(nullptr, 0), nullptr);
    Node *last = row->insert(window.context.create(Type::box), 1000);
    EXPECT_EQ(row->child(4), last);
    row->remove_children();
    EXPECT_EQ(row->child_count(), 0U);
}

TEST(Tree, StatesHaveAnOrder) {
    Window window;
    Node *node = window.add(Type::button);
    const auto width = [&] { return node->get(Prop::radius).number(); };
    node->set(Prop::radius, px(1));
    node->set(Prop::radius, px(2), State::hover);
    node->set(Prop::radius, px(3), State::pressed);
    node->set(Prop::radius, px(4), State::disabled);
    window.frame();
    EXPECT_EQ(width(), 1);
    const paint::Rect box = node->box();
    node->set(Prop::height, px(20));
    window.frame();
    window.move(box.x + 1, box.y + 1);
    EXPECT_EQ(width(), 2);
    window.button(true);
    EXPECT_EQ(width(), 3);
    node->unset(Prop::radius, State::pressed);
    EXPECT_EQ(width(), 2);
    node->set(Prop::enabled, Value::boolean(false));
    EXPECT_EQ(width(), 4);
    node->set(Prop::enabled, Value::boolean(true));
    node->unset(Prop::radius);
    node->unset(Prop::radius, State::hover);
    EXPECT_EQ(width(), 0);
}

TEST(Tree, HandlersAndNamesHaveNoStates) {
    Window window;
    Node *node = window.add(Type::button);
    EXPECT_FALSE(node->set(Prop::on_click, window.note(), State::hover));
    EXPECT_TRUE(node->set(Prop::on_click, window.note()));
}

TEST(Tree, InheritedPropertiesFollowTheTree) {
    Window window;
    Node *row = window.add(Type::row);
    row->set(Prop::size, px(20));
    Node *text = window.add(Type::text, row);
    EXPECT_EQ(text->get(Prop::size).number(), 20);
    text->set(Prop::size, px(8));
    EXPECT_EQ(text->get(Prop::size).number(), 8);
    text->unset(Prop::size);
    EXPECT_EQ(text->get(Prop::size).number(), 20);
    // Others are not inherited.
    row->set(Prop::background, Value::color({1, 1, 1, 1}));
    EXPECT_FALSE(text->get(Prop::background));
}

TEST(Tree, DumpIsJsonWhateverTheText) {
    Window window;
    window.tree.root().set(Prop::id, Value::text("main"));
    Node *button = window.add(Type::button);
    button->set(Prop::label, Value::text("quote \" slash \\ line \n tab \t bell \a"));
    button->set(Prop::role, Value::choice(Role::menu_item));
    button->set(Prop::text, Value::text("broken \xff\xc3( \xed\xa0\x80 end\xe2"));
    window.add(Type::slider)->set(Prop::value, px(0.1F));
    window.add(Type::list);
    window.add(Type::switch_);
    window.add(Type::text)->set(Prop::visible, Value::boolean(false));
    window.frame();
    const std::string dump = window.tree.dump();
    EXPECT_TRUE(Json(dump).valid()) << dump;
    EXPECT_NE(dump.find(R"("id":"main","x":0,"y":0,"width":200,"height":100)"), std::string::npos)
        << dump;
    EXPECT_NE(dump.find(R"("role":"menu_item")"), std::string::npos);
    EXPECT_NE(dump.find(R"("visible":false)"), std::string::npos);
    EXPECT_NE(dump.find(R"("value":0.1,)"), std::string::npos) << dump;
}

TEST(Tree, FontsAndScaleMayChange) {
    Window window(200, 100);
    Node *text = window.add(Type::text);
    text->set(Prop::text, Value::text("abc"));
    text->set(Prop::size, px(10));
    window.frame();
    window.text.layouts = 0;
    window.context.fonts_changed();
    window.frame();
    EXPECT_GT(window.text.layouts, 0);
    window.tree.resize(200, 100, 2);
    window.frame();
    EXPECT_EQ(text->box().height, 12.5F);
    window.check_picture();
}

// Sets random properties on random elements, moves the pointer, types and
// waits. After each frame, drawing only the damage must have led to the same
// picture as drawing everything.
class Random : public testing::TestWithParam<std::uint32_t> {
  protected:
    std::uint32_t next(std::uint32_t below) {
        seed_ = seed_ * 1664525 + 1013904223;
        return (seed_ >> 8) % below;
    }
    float number() {
        switch (next(12)) {
        case 0:
            return 1e9F;
        case 1:
            return -1e9F;
        case 2:
            return std::numeric_limits<float>::infinity();
        case 3:
            return std::numeric_limits<float>::quiet_NaN();
        case 4:
            return 0;
        default:
            return static_cast<float>(next(400)) / 8 - 5;
        }
    }
    paint::Color color() {
        return {static_cast<std::uint8_t>(next(256)), static_cast<std::uint8_t>(next(256)),
                static_cast<std::uint8_t>(next(256)),
                static_cast<std::uint8_t>(next(3) == 0 ? next(256) : 255)};
    }
    Value value(Window &window, Prop prop) {
        const PropInfo &about = info(prop);
        if (prop >= Prop::on_click) {
            return window.on([this, &window](Node &node, const Event &) {
                if (quiet) {
                    return false;
                }
                Node *around = &node;
                for (std::uint32_t i = next(3); i != 0 && around->parent() != nullptr; --i) {
                    around = around->parent();
                }
                note("handler of", node);
                const bool done = next(2) == 0;
                switch (next(12)) {
                case 0:
                    if (around->parent() != nullptr) {
                        around->remove();
                    }
                    break;
                case 1:
                    around->remove_children();
                    break;
                case 2:
                    toggle(Prop::visible, next(2) == 0 ? *around : *pick(window));
                    break;
                case 3:
                    toggle(Prop::enabled, *around);
                    break;
                case 4:
                    pick(window)->focus();
                    break;
                case 5:
                    window.tree.clear_focus();
                    break;
                case 6:
                    around->move_to(0);
                    break;
                case 7:
                    if (Node *child = around->append(
                            window.context.create(static_cast<Type>(next(type_count))));
                        child != nullptr) {
                        child->set(Prop::autofocus, Value::boolean(true));
                    }
                    break;
                case 8:
                    change(window);
                    change(window);
                    break;
                default:
                    break;
                }
                return done;
            });
        }
        switch (next(12)) {
        case 0:
            return Value::percent(number());
        case 1:
            return Value::automatic();
        case 2:
            return Value::edges({number(), number(), number(), number()});
        case 3:
            return Value::boolean(next(2) == 0);
        case 4:
            return Value::color(color());
        case 5: {
            const std::array<paint::Stop, 2> stops{{{0, color()}, {1, color()}}};
            return Value::gradient(paint::Fill::Kind::linear, number(), stops);
        }
        case 6: {
            const paint::Shadow shadow{.x = static_cast<float>(next(8)),
                                       .y = static_cast<float>(next(8)) - 4,
                                       .blur = static_cast<float>(next(10)),
                                       .spread = static_cast<float>(next(6)) - 3,
                                       .color = color(),
                                       .inside = next(3) == 0};
            return Value::shadows({&shadow, 1});
        }
        case 7: {
            Transition all;
            all.duration = static_cast<float>(next(5)) / 20;
            all.delay = static_cast<float>(next(3)) / 50;
            // Curves that go too far, also by more than any number can hold.
            const std::array<Easing, 4> curves{{all.easing,
                                                {0.34F, 1.56F, 0.64F, 1},
                                                {0.3F, -30, 0.7F, 30},
                                                {0.3F, -1e38F, 0.7F, 1e38F}}};
            all.easing = curves[next(4)];
            return Value::transitions({&all, 1});
        }
        case 8:
            return Value::choice(next(7));
        case 9: {
            const std::array<std::string_view, 6> texts{
                "", "a", "some words", "\u05d0\u05d1\u05d2", "x\ny\nz", "\xff\xc3 broken"};
            const std::string_view text = texts[next(texts.size())];
            if (next(2) == 0) {
                return Value::text(text);
            }
            std::vector<StyledPart> parts;
            for (std::uint32_t at = 0; at < 6; at += 1 + next(3)) {
                StyledPart &part = parts.emplace_back();
                part.begin = at;
                part.end = at + next(4);
                if (next(2) == 0) {
                    part.color = color();
                }
                if (next(3) == 0) {
                    part.background = color();
                }
                if (next(3) == 0) {
                    part.size = number();
                    part.underline = true;
                }
                if (next(3) == 0) {
                    part.cursor = static_cast<std::uint8_t>(next(40));
                }
                part.link = next(3) == 0 ? "link" : "";
                part.on_click = next(3) == 0 ? value(window, Prop::on_click).index() : 0;
            }
            return Value::parts(text, parts);
        }
        default:
            // Something that this property takes, to get further than its check.
            if (about.choices != Choices::none) {
                return Value::choice(next(6));
            }
            return px(number());
        }
    }
    Node *pick(Window &window) {
        Node *node = &window.tree.root();
        while (node->child_count() != 0 && next(4) != 0) {
            node = node->child(next(static_cast<std::uint32_t>(node->child_count())));
        }
        return node;
    }
    bool quiet = false; // handlers change nothing any more
    // What happened since the last frame, to understand a failure.
    std::string happened;
    void note(std::string_view what, const Node &node) {
        happened += std::string(what) + " " + std::string(name(node.type())) + " at " +
                    std::to_string(node.box().x) + "," + std::to_string(node.box().y) + "\n";
    }

    void toggle(Prop prop, Node &node) {
        if (node.parent() != nullptr || next(4) == 0) {
            note(std::string("toggle ") + std::string(info(prop).name) + " of", node);
            node.set(prop, Value::boolean(!node.get(prop).boolean()));
        }
    }

    void change(Window &window) {
        Node *node = pick(window);
        switch (next(14)) {
        case 0:
            if (node->parent() != nullptr && next(2) == 0) {
                note("remove", *node);
                node->remove();
            }
            break;
        case 1:
        case 2:
        case 3:
            if (window.context.node_count() < 60) {
                const auto type = static_cast<Type>(next(type_count));
                note(std::string("append ") + std::string(name(type)) + " to", *node);
                node->append(window.context.create(type));
            }
            break;
        case 9: {
            const Defaults::Group group =
                next(3) == 0   ? Defaults::Group::all()
                : next(3) == 0 ? Defaults::Group(static_cast<Surface>(next(surface_count)))
                               : Defaults::Group(static_cast<Type>(next(type_count)));
            const auto prop = static_cast<Prop>(next(prop_count));
            const auto state = next(2) == 0 ? static_cast<State>(next(state_count)) : State::normal;
            if (prop < Prop::on_click && defaults_.set(group, prop, value(window, prop), state)) {
                happened += "default " + std::string(info(prop).name) + " in state " +
                            std::to_string(static_cast<int>(state)) + " for group " +
                            std::to_string(group.number()) + "\n";
                window.tree.use(std::make_shared<Defaults>(defaults_),
                                static_cast<Surface>(next(surface_count)));
            }
            break;
        }
        case 4:
            note("move", *node);
            node->move_to(next(4));
            break;
        case 5:
            note("unset", *node);
            node->unset(static_cast<Prop>(next(prop_count)), static_cast<State>(next(state_count)));
            break;
        case 6:
            toggle(Prop::visible, *node);
            break;
        case 7:
            toggle(Prop::enabled, *node);
            break;
        case 8:
            note("focus", *node);
            node->scroll_into_view();
            node->select_all();
            node->focus(); // its handler can remove it
            break;
        default: {
            // Often another value for what was changed before: the old one must leave
            // nothing behind.
            auto prop = static_cast<Prop>(next(prop_count));
            if (Node *old = window.context.find(last_node_); old != nullptr && next(3) == 0) {
                node = old;
                prop = last_prop_;
            }
            last_node_ = node->handle();
            last_prop_ = prop;
            const auto state = next(3) == 0 ? static_cast<State>(next(state_count)) : State::normal;
            if (node->set(prop, value(window, prop), state)) {
                note("set " + std::string(info(prop).name) + " in state " +
                         std::to_string(static_cast<int>(state)) + " of",
                     *node);
            }
            break;
        }
        }
    }
    void input(Window &window) {
        const auto at = [&] { return static_cast<float>(next(130)) - 5; };
        const std::uint32_t kind = next(14);
        happened += "input " + std::to_string(kind) + "\n";
        switch (kind) {
        case 0:
            window.button(true, static_cast<Button>(next(6)));
            break;
        case 1:
            window.button(false, static_cast<Button>(next(6)));
            break;
        case 2:
            window.tree.pointer_leave();
            break;
        case 3:
            window.tree.pointer_scroll({.delta = {number(), number()},
                                        .notches = {0, next(2) == 0 ? 1.F : 0.F},
                                        .finished = next(4) == 0},
                                       {}, window.now);
            break;
        case 4: {
            const std::array<Key, 12> keys{Key::tab,  Key::left,   Key::right,     Key::enter,
                                           Key::home, Key::remove, Key::space,     Key::backspace,
                                           Key::end,  Key::up,     Key::page_down, Key::left_tab};
            window.key(keys[next(keys.size())], {.shift = next(3) == 0, .control = next(4) == 0});
            break;
        }
        case 5:
            window.type("a b");
            break;
        case 6:
            window.tree.paste("pasted \xff");
            break;
        case 7:
            window.tree.compose(next(2) == 0 ? "ni" : "", next(4));
            break;
        case 8:
            window.tree.commit("\u4f60");
            break;
        case 9:
            window.tree.touch_down(1, {at(), at()}, window.now);
            break;
        case 10:
            window.tree.touch_move(1, {at(), at()}, window.now);
            break;
        case 11:
            next(3) == 0 ? window.tree.touch_cancel() : window.tree.touch_up(1, window.now);
            break;
        case 12:
            window.wake();
            break;
        default:
            window.move(at(), at());
        }
    }

  private:
    std::uint32_t seed_ = GetParam();
    Defaults defaults_;
    Handle last_node_;
    Prop last_prop_ = Prop::width;
};

TEST_P(Random, DamageIsAlwaysEnough) {
    const std::array<float, 4> scales{1, 1.25F, 1.5F, 2};
    Window window(120, 80, scales[next(4)]);
    window.fill = [&](Node &, std::size_t index, Node &row) {
        row.set(Prop::background, Value::color({static_cast<std::uint8_t>(index), 9, 9, 200}));
        Node *text = row.append(window.context.create(Type::text));
        text->set(Prop::text, Value::text(std::to_string(index)));
    };
    for (int step = 0; step < 150; ++step) {
        happened.clear();
        for (std::uint32_t i = next(6); i != 0; --i) {
            change(window);
        }
        for (std::uint32_t i = 1 + next(3); i != 0; --i) {
            input(window);
            if (next(3) == 0) {
                change(window);
            }
        }
        for (const paint::Area &area : window.frame(std::chrono::milliseconds(next(40))).areas()) {
            happened += "drew " + std::to_string(area.x) + "," + std::to_string(area.y) + " " +
                        std::to_string(area.width) + "x" + std::to_string(area.height) + "\n";
        }
        window.check_picture();
        if (HasFatalFailure()) {
            FAIL() << "seed " << GetParam() << ", step " << step << "\n"
                   << happened << window.tree.dump();
        }
        if (step % 10 == 0) {
            const std::string dump = window.tree.dump();
            ASSERT_TRUE(Json(dump).valid()) << dump;
        }
        if (next(20) == 0) {
            // Room for the shadow of the root.
            const auto side = [&] { return static_cast<float>(next(next(2) == 0 ? 10 : 90)); };
            window.tree.resize(120, 80, window.tree.scale(), {side(), side(), side(), side()});
        }
        if (step % 40 == 39) {
            window.hide();
            change(window);
            EXPECT_FALSE(window.frame_wanted);
            window.tree.show();
        }
    }
    // It always comes to rest, unless a handler keeps changing it.
    quiet = true;
    window.settle();
    window.check_picture();
    window.tree.root().remove_children();
    window.settle();
    EXPECT_EQ(window.context.node_count(), 1U);
}

// MINNOW_SEEDS=5000 tries that many instead.
std::uint32_t seeds() {
    const char *wanted = std::getenv("MINNOW_SEEDS");
    const long count = wanted != nullptr ? std::strtol(wanted, nullptr, 10) : 0;
    return count > 0 ? static_cast<std::uint32_t>(count) : 200;
}

INSTANTIATE_TEST_SUITE_P(Seeds, Random, testing::Range(1U, seeds() + 1));

} // namespace
} // namespace minnow::ui
