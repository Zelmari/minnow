#include "support.hpp"

#include <gtest/gtest.h>

#include <fstream>
#include <sstream>

namespace minnow::ui {
namespace {

using namespace test;

struct Entry {
    explicit Entry(float width = 200) : window(400, 60) {
        node = window.add(Type::entry);
        node->set(Prop::width, px(width));
        node->set(Prop::size, px(10)); // letters are 5 wide
        node->set(Prop::align_self, Value::choice(Align::start));
        node->set(Prop::on_change, window.on([this](Node &, const Event &event) {
            changes.emplace_back(event.text);
            return true;
        }));
        window.frame();
        node->focus();
        window.settle();
    }
    Window window;
    Node *node;
    std::vector<std::string> changes;
};

TEST(Entry, TypingMovingAndSelecting) {
    Entry entry;
    Window &window = entry.window;
    window.type("hello world");
    EXPECT_EQ(entry.node->text(), "hello world");
    EXPECT_EQ(entry.changes.size(), 11U);
    EXPECT_EQ(entry.changes.back(), "hello world");
    window.key(Key::left);
    window.type("X");
    EXPECT_EQ(entry.node->text(), "hello worlXd");
    window.key(Key::left, {.control = true});
    window.type("_");
    EXPECT_EQ(entry.node->text(), "hello _worlXd");
    window.key(Key::home);
    window.key(Key::right, {.shift = true});
    window.key(Key::right, {.shift = true});
    window.key(Key::remove);
    EXPECT_EQ(entry.node->text(), "llo _worlXd");
    window.key(Key::end);
    window.key(Key::backspace, {.control = true});
    EXPECT_EQ(entry.node->text(), "llo ");
    window.key(Key::a, {.control = true});
    window.type("new");
    EXPECT_EQ(entry.node->text(), "new");
    window.key(Key::z, {.control = true});
    EXPECT_EQ(entry.node->text(), "llo ");
    window.key(Key::z, {.shift = true, .control = true});
    EXPECT_EQ(entry.node->text(), "new");
    window.settle();
    window.check_picture();
}

TEST(Entry, ArrowsGoWhereTheyPointInRightToLeftText) {
    Entry entry;
    entry.window.type("\u05d0\u05d1\u05d2");
    entry.window.settle();
    entry.window.key(Key::right); // towards the beginning
    entry.window.type("x");
    EXPECT_EQ(entry.node->text(), "\u05d0\u05d1x\u05d2");
}

TEST(Entry, MouseSelects) {
    Entry entry;
    Window &window = entry.window;
    window.type("one two three");
    window.settle();
    const float x = entry.node->box().x;
    window.move(x + 20, 5);
    EXPECT_EQ(window.cursor, Cursor::text);
    window.button(true);
    window.move(x + 35, 5);
    window.button(false);
    EXPECT_EQ(window.primary, "two");
    window.key(Key::c, {.control = true});
    EXPECT_EQ(window.clipboard, "two");
    window.now += 1s;
    window.click(x + 45, 5);
    window.click(x + 45, 5);
    EXPECT_EQ(window.primary, "three");
    window.click(x + 45, 5);
    EXPECT_EQ(window.primary, "one two three");
    window.now += 1s;
    window.click(x, 5);
    window.move(x + 15, 5);
    window.button(true, Button::left, {.shift = true});
    window.button(false);
    EXPECT_EQ(window.primary, "one");
    window.settle();
    window.check_picture();
}

TEST(Entry, Clipboard) {
    Entry entry;
    Window &window = entry.window;
    window.clipboard = "a\nb\r\n";
    window.key(Key::v, {.control = true});
    EXPECT_EQ(entry.node->text(), "a b");
    window.key(Key::a, {.control = true});
    window.key(Key::x, {.control = true});
    EXPECT_EQ(entry.node->text(), "");
    EXPECT_EQ(window.clipboard, "a b");
    window.primary = "middle";
    window.click(entry.node->box().x + 2, 5, Button::middle);
    EXPECT_EQ(entry.node->text(), "middle");
    entry.node->set(Prop::read_only, Value::boolean(true));
    window.key(Key::a, {.control = true});
    window.key(Key::x, {.control = true});
    EXPECT_EQ(window.clipboard, "middle");
    window.type("x");
    window.key(Key::backspace);
    window.tree.paste("x");
    EXPECT_EQ(entry.node->text(), "middle");
}

TEST(Entry, LongTextScrollsWithTheCaret) {
    Entry entry(50);
    Window &window = entry.window;
    window.type("0123456789abcdefghij");
    window.settle();
    window.check_picture();
    const auto caret = [&] { return window.canvas.boxes.back(); };
    window.key(Key::home);
    window.settle();
    EXPECT_EQ(caret().x, entry.node->box().x);
    window.key(Key::end);
    window.settle();
    EXPECT_LE(caret().x + caret().width, entry.node->box().x + 50);
    EXPECT_GE(caret().x, entry.node->box().x + 45);
    window.check_picture();
}

TEST(Entry, EnterSubmitsAndTheTextCanBeSet) {
    Entry entry;
    std::string submitted;
    entry.node->set(Prop::on_submit, entry.window.on([&](Node &, const Event &event) {
        submitted = event.text;
        return true;
    }));
    entry.window.type("go");
    EXPECT_TRUE(entry.window.key(Key::enter));
    EXPECT_EQ(submitted, "go");
    entry.changes.clear();
    entry.node->set(Prop::text, Value::text("from outside"));
    EXPECT_EQ(entry.node->text(), "from outside");
    // Only what the user does is reported.
    EXPECT_TRUE(entry.changes.empty());
    entry.node->clear();
    EXPECT_EQ(entry.node->text(), "");
}

TEST(Entry, UndoWorksIfTheConfigKeepsTheText) {
    Window window;
    Node *entry = window.add(Type::entry);
    entry->set(Prop::on_change, window.on([](Node &node, const Event &event) {
        node.set(Prop::text, Value::text(std::string(event.text)));
        return true;
    }));
    window.frame();
    entry->focus();
    window.type("one two");
    EXPECT_EQ(entry->text(), "one two");
    window.key(Key::z, {.control = true});
    EXPECT_EQ(entry->text(), "one");
    window.key(Key::z, {.shift = true, .control = true});
    EXPECT_EQ(entry->text(), "one two");
    // Another text is a new beginning.
    entry->set(Prop::text, Value::text("three"));
    window.key(Key::z, {.control = true});
    EXPECT_EQ(entry->text(), "three");
}

TEST(Entry, PlaceholderShowsWhileEmpty) {
    Entry entry;
    Window &window = entry.window;
    window.text.seen.clear();
    entry.node->set(Prop::placeholder, Value::text("Search"));
    window.settle();
    EXPECT_EQ(window.text.seen.back(), "Search");
    window.check_picture();
    window.type("x");
    window.settle();
    EXPECT_EQ(window.text.seen.back(), "x");
    window.check_picture();
}

TEST(Entry, InputMethodsComposeAndCommit) {
    Entry entry;
    Window &window = entry.window;
    EXPECT_TRUE(window.text_input.active);
    window.type("ab");
    window.key(Key::left);
    window.settle();
    EXPECT_EQ(window.text_input_text, "ab");
    EXPECT_EQ(window.text_input.cursor, 1U);
    EXPECT_EQ(window.text_input.caret.x, entry.node->box().x + 5);
    entry.changes.clear();
    window.tree.compose("ni", 2);
    window.settle();
    EXPECT_EQ(window.text.seen.back(), "anib");
    EXPECT_EQ(entry.node->text(), "ab");
    EXPECT_TRUE(entry.changes.empty());
    window.check_picture();
    window.tree.commit("\u4f60");
    EXPECT_EQ(entry.node->text(), "a\u4f60b");
    window.tree.delete_around(3, 1);
    EXPECT_EQ(entry.node->text(), "a");
    window.tree.compose("x", 1);
    window.tree.clear_focus();
    window.settle();
    EXPECT_EQ(entry.node->text(), "a");
    EXPECT_FALSE(window.text_input.active);
    window.check_picture();
}

TEST(Entry, InputMethodsCannotCutCharacters) {
    Window window;
    Node *entry = window.add(Type::entry);
    std::string told;
    entry->set(Prop::on_change, window.on([&](Node &, const Event &event) {
        told = event.text;
        return true;
    }));
    window.frame();
    entry->focus();
    window.frame();
    // Each of these letters has three bytes.
    window.tree.commit("ab\u4f60\u597d");
    window.tree.delete_around(1, 0);
    EXPECT_EQ(told, "ab\u4f60");
    window.key(Key::left);
    window.tree.delete_around(1, 2);
    EXPECT_EQ(told, "a");

    entry->clear();
    std::string longer(3999, 'a');
    window.tree.compose(longer + "\u4f60", 4001);
    window.frame();
    EXPECT_EQ(window.text.seen.back(), longer);
}

TEST(Entry, ComposingReplacesTheSelection) {
    Window window;
    Node *entry = window.add(Type::entry);
    entry->set(Prop::on_change, window.note());
    window.frame();
    entry->focus();
    window.tree.commit("hello");
    entry->select_all();
    window.take_log();
    window.tree.compose("n", 1);
    EXPECT_EQ(entry->text(), "");
    EXPECT_EQ(window.take_log(), "on_change ");
    window.tree.compose("ni", 2);
    window.tree.compose("", 0);
    EXPECT_EQ(window.take_log(), "");
    window.key(Key::z, {.control = true});
    EXPECT_EQ(entry->text(), "hello");
}

TEST(Entry, NothingIsWaitingWhileTheCaretIsShown) {
    Entry entry;
    entry.window.type("abc");
    entry.window.settle();
    const int frames = entry.window.frames_requested;
    EXPECT_FALSE(entry.window.timer);
    entry.window.tree.update(entry.window.now + 10s);
    EXPECT_EQ(entry.window.frames_requested, frames);
}

TEST(Password, NobodyElseSeesTheLetters) {
    Entry entry;
    Window &window = entry.window;
    entry.node->set(Prop::password, Value::boolean(true));
    std::vector<std::uint32_t> keys;
    window.tree.root().set(Prop::on_key, window.on([&](Node &, const Event &event) {
        keys.push_back(static_cast<std::uint32_t>(event.key));
        EXPECT_TRUE(event.text.empty() || event.modifiers.control);
        return false;
    }));
    window.settle();
    EXPECT_FALSE(window.text_input.active);
    window.text.seen.clear();
    entry.changes.clear();
    window.type("s3cr\u00e9t");
    window.key(Key::escape);
    window.settle();
    const auto secret = entry.node->secret();
    EXPECT_EQ(std::string_view(secret.data(), secret.size()), "s3cr\u00e9t");
    EXPECT_EQ(entry.node->text(), "");
    EXPECT_EQ(keys, std::vector<std::uint32_t>{static_cast<std::uint32_t>(Key::escape)});
    for (const std::string &change : entry.changes) {
        EXPECT_EQ(change, "");
    }
    EXPECT_EQ(entry.changes.size(), 6U);
    for (const std::string &text : window.text.seen) {
        EXPECT_EQ(text.find_first_not_of("\u2022"), std::string::npos) << text;
    }
    EXPECT_EQ(window.tree.dump().find("s3c"), std::string::npos);
    // Nor the clipboard, nor does undo bring anything back.
    window.key(Key::a, {.control = true});
    window.key(Key::c, {.control = true});
    window.key(Key::x, {.control = true});
    EXPECT_EQ(window.clipboard, "");
    window.click(entry.node->box().x + 3, 5);
    window.click(entry.node->box().x + 3, 5);
    EXPECT_EQ(window.primary, "");
    window.key(Key::backspace);
    EXPECT_TRUE(entry.node->secret().empty());
    window.key(Key::z, {.control = true});
    EXPECT_TRUE(entry.node->secret().empty());
    window.settle();
    window.check_picture();
}

TEST(Password, EditingWorks) {
    Entry entry;
    Window &window = entry.window;
    entry.node->set(Prop::password, Value::boolean(true));
    const auto text = [&] {
        const auto secret = entry.node->secret();
        return std::string(secret.data(), secret.size());
    };
    window.settle();
    window.type("\u00e4b");
    window.key(Key::left);
    window.key(Key::left);
    window.type("x");
    EXPECT_EQ(text(), "x\u00e4b");
    window.key(Key::remove);
    EXPECT_EQ(text(), "xb");
    window.clipboard = "pasted\n";
    window.key(Key::v, {.control = true});
    EXPECT_EQ(text(), "xpastedb");
    window.tree.paste(std::string(2000, 'x'));
    EXPECT_EQ(text(), "xpastedb");
    entry.node->clear();
    EXPECT_EQ(text(), "");
    window.type("abc");
    entry.node->set(Prop::password, Value::boolean(false));
    EXPECT_EQ(entry.node->text(), "");
}

// Searches all memory of this program that can be written. What the test itself
// knows about the letters is only a pattern to compare with.
TEST(Password, LeavesNoCopyInMemory) {
    Entry entry;
    Window &window = entry.window;
    entry.node->set(Prop::password, Value::boolean(true));
    window.settle();
    constexpr std::size_t length = 24;
    const auto letter = [](std::size_t i) { return static_cast<char>('A' + (i * 7 + 3) % 26); };
    for (std::size_t i = 0; i < length; ++i) {
        const char typed = letter(i);
        window.tree.key_press(
            {.key = Key::none, .text = std::string_view(&typed, 1), .modifiers = {}}, window.now);
        window.settle();
    }
    ASSERT_EQ(entry.node->secret().size(), length);
    const auto count = [&] {
        int found = 0;
        std::ifstream maps("/proc/self/maps");
        std::string line;
        std::vector<std::pair<std::uintptr_t, std::uintptr_t>> areas;
        while (std::getline(maps, line)) {
            std::uintptr_t begin = 0;
            std::uintptr_t end = 0;
            char dash = 0;
            std::string access;
            std::istringstream in(line);
            in >> std::hex >> begin >> dash >> end >> access;
            if (access.starts_with("rw") && line.find("[v") == std::string::npos) {
                areas.emplace_back(begin, end);
            }
        }
        std::ifstream memory("/proc/self/mem", std::ios::binary);
        std::vector<char> bytes;
        for (const auto &[begin, end] : areas) {
            if (end - begin > (std::size_t{256} << 20)) {
                continue;
            }
            bytes.resize(end - begin);
            memory.clear();
            memory.seekg(static_cast<std::streamoff>(begin));
            memory.read(bytes.data(), static_cast<std::streamsize>(bytes.size()));
            const auto size = static_cast<std::size_t>(memory.gcount());
            for (std::size_t at = 0; at + 8 <= size; ++at) {
                std::size_t same = 0;
                while (same < 8 && bytes[at + same] == letter(same + 4)) {
                    ++same;
                }
                found += same == 8 ? 1 : 0;
            }
            std::ranges::fill(bytes, '\0');
        }
        return found;
    };
    EXPECT_EQ(count(), 1);
    entry.node->clear();
    EXPECT_EQ(count(), 0);
}

} // namespace
} // namespace minnow::ui
