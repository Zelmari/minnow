#include "wayland/keyboard.hpp"

#include <cstdlib>
#include <gtest/gtest.h>
#include <linux/input-event-codes.h>
#include <string>
#include <xkbcommon/xkbcommon.h>

namespace minnow::wayland {
namespace {

std::string keymap(const char *layouts, const char *variants = "") {
    auto *context = xkb_context_new(XKB_CONTEXT_NO_FLAGS);
    const xkb_rule_names names{
        .rules = "evdev", .model = "pc105", .layout = layouts, .variant = variants, .options = ""};
    auto *map = xkb_keymap_new_from_names(context, &names, XKB_KEYMAP_COMPILE_NO_FLAGS);
    char *text = xkb_keymap_get_as_string(map, XKB_KEYMAP_FORMAT_TEXT_V1);
    std::string result = text;
    std::free(text);
    xkb_keymap_unref(map);
    xkb_context_unref(context);
    return result;
}

class KeyboardTest : public testing::Test {
  protected:
    void SetUp() override { setenv("LC_ALL", "en_US.UTF-8", 1); }

    void use(const char *layouts, const char *variants = "") {
        auto created = Keyboard::create(keymap(layouts, variants));
        ASSERT_TRUE(created) << created.error().message;
        keyboard = std::move(*created);
    }
    KeyEvent press(std::uint32_t key, bool compose = true, bool repeated = false) {
        KeyEvent event{.pressed = true, .repeated = repeated, .key = key};
        text = keyboard->translate(event, compose);
        return event;
    }

    // As sent in wl_keyboard.modifiers for the usual layouts.
    static constexpr std::uint32_t shift = 1, caps = 2, control = 4, alt = 8, super = 64;
    std::unique_ptr<Keyboard> keyboard;
    std::string text;
};

TEST_F(KeyboardTest, TypesLetters) {
    use("us");
    auto event = press(KEY_A);
    EXPECT_EQ(event.symbol, unsigned{XKB_KEY_a});
    EXPECT_EQ(text, "a");
    EXPECT_EQ(event.modifiers, Modifiers{});
    keyboard->set_modifiers(shift, 0, 0, 0);
    event = press(KEY_A);
    EXPECT_EQ(event.symbol, unsigned{XKB_KEY_A});
    EXPECT_EQ(event.shortcut, unsigned{XKB_KEY_a});
    EXPECT_EQ(text, "A");
    EXPECT_TRUE(event.modifiers.shift);
    keyboard->set_modifiers(0, 0, caps, 0);
    event = press(KEY_A);
    EXPECT_EQ(text, "A");
    EXPECT_TRUE(event.modifiers.caps_lock);
    EXPECT_FALSE(event.modifiers.shift);
}

TEST_F(KeyboardTest, KeysWithoutTextHaveNone) {
    use("us");
    for (const auto key : {KEY_ENTER, KEY_ESC, KEY_TAB, KEY_BACKSPACE, KEY_DELETE, KEY_LEFT, KEY_F1,
                           KEY_LEFTSHIFT}) {
        press(static_cast<std::uint32_t>(key));
        EXPECT_EQ(text, "") << key;
    }
    EXPECT_EQ(press(KEY_ENTER).symbol, unsigned{XKB_KEY_Return});
    EXPECT_EQ(press(KEY_ENTER).shortcut, unsigned{XKB_KEY_Return});
    press(KEY_SPACE);
    EXPECT_EQ(text, " ");
}

TEST_F(KeyboardTest, ShortcutsAreNotText) {
    use("us");
    for (const auto modifier : {control, alt, super}) {
        keyboard->set_modifiers(modifier, 0, 0, 0);
        const auto event = press(KEY_C);
        EXPECT_EQ(text, "");
        EXPECT_EQ(event.shortcut, unsigned{XKB_KEY_c});
    }
}

TEST_F(KeyboardTest, ShortcutsWorkOnOtherAlphabets) {
    use("us,ru");
    keyboard->set_modifiers(control, 0, 0, 1);
    auto event = press(KEY_C);
    EXPECT_EQ(event.symbol, unsigned{XKB_KEY_Cyrillic_es});
    EXPECT_EQ(event.shortcut, unsigned{XKB_KEY_c});
    EXPECT_TRUE(event.modifiers.control);
    keyboard->set_modifiers(0, 0, 0, 1);
    press(KEY_C);
    EXPECT_EQ(text, "с"); // Cyrillic
    // Without a Latin layout there is nothing better than the letter itself.
    use("ru");
    event = press(KEY_C);
    EXPECT_EQ(event.shortcut, unsigned{XKB_KEY_Cyrillic_es});
}

TEST_F(KeyboardTest, LayoutsWithAThirdLevelTypeIt) {
    use("de");
    // AltGr is no shortcut.
    keyboard->set_modifiers(1U << 7, 0, 0, 0); // Mod5
    press(KEY_Q);
    EXPECT_EQ(text, "@");
}

TEST_F(KeyboardTest, DeadKeysCombine) {
    use("de");
    press(KEY_EQUAL); // dead_acute
    EXPECT_EQ(text, "");
    // Shift in between changes nothing.
    keyboard->set_modifiers(shift, 0, 0, 0);
    press(KEY_LEFTSHIFT);
    EXPECT_EQ(text, "");
    const auto event = press(KEY_E);
    EXPECT_EQ(text, "É");
    EXPECT_EQ(event.symbol, unsigned{XKB_KEY_Eacute});
    // Held down it repeats the plain letter, without a new sequence.
    press(KEY_E, true, true);
    EXPECT_EQ(text, "E");
}

TEST_F(KeyboardTest, WrongSequencesEndQuietly) {
    use("de");
    press(KEY_EQUAL);
    press(KEY_Q);
    EXPECT_EQ(text, "");
    press(KEY_Q);
    EXPECT_EQ(text, "q");
    press(KEY_EQUAL);
    keyboard->reset_compose();
    press(KEY_E);
    EXPECT_EQ(text, "e");
}

TEST_F(KeyboardTest, WithoutComposeDeadKeysDoNothing) {
    use("de");
    EXPECT_EQ(press(KEY_EQUAL, false).symbol, unsigned{XKB_KEY_dead_acute});
    EXPECT_EQ(text, "");
    press(KEY_E, false);
    EXPECT_EQ(text, "e");
}

TEST_F(KeyboardTest, OnlySomeKeysRepeat) {
    use("us");
    EXPECT_TRUE(keyboard->repeats(KEY_A));
    EXPECT_TRUE(keyboard->repeats(KEY_BACKSPACE));
    EXPECT_FALSE(keyboard->repeats(KEY_LEFTSHIFT));
    EXPECT_FALSE(keyboard->repeats(0xffffffff));
}

TEST_F(KeyboardTest, StrangeKeysAndReleasesAreHarmless) {
    use("us");
    for (const std::uint32_t key : {0U, 5000U, 0x7fffffffU, 0xffffffffU}) {
        const auto event = press(key);
        EXPECT_EQ(event.symbol, unsigned{XKB_KEY_NoSymbol}) << key;
        EXPECT_EQ(text, "");
    }
    KeyEvent released{.pressed = false, .key = KEY_A};
    EXPECT_EQ(keyboard->translate(released, true), "");
    EXPECT_EQ(released.symbol, unsigned{XKB_KEY_a});
}

TEST_F(KeyboardTest, BrokenKeymapsAreErrors) {
    EXPECT_FALSE(Keyboard::create(""));
    EXPECT_FALSE(Keyboard::create("xkb_keymap { nonsense"));
    auto half = keymap("us");
    half.resize(half.size() / 2);
    const auto result = Keyboard::create(half);
    ASSERT_FALSE(result);
    EXPECT_NE(result.error().message.find("keyboard layout"), std::string::npos);
}

} // namespace
} // namespace minnow::wayland
