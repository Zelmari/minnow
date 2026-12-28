#include "fixture.hpp"
#include "keymap.hpp"
#include "wayland/seat.hpp"
#include "wayland/session_lock.hpp"

#include <cstdlib>
#include <fcntl.h>
#include <filesystem>
#include <fstream>
#include <linux/input-event-codes.h>
#include <random>
#include <sys/mman.h>
#include <unistd.h>
#include <xkbcommon/xkbcommon.h>

namespace minnow::wayland {
namespace {

using Kind = PointerEvent::Kind;

class InputTest : public WaylandTest {
  protected:
    void SetUp() override {
        setenv("LC_ALL", "en_US.UTF-8", 1);
        start({});
    }
    void start(test::Compositor::Options options) {
        WaylandTest::start(std::move(options));
        for (const auto &item : compositor->seats) {
            item->keymap = keymap("us");
        }
        settle();
    }
    test::Seat &seat(std::size_t index = 0) { return *compositor->seats.at(index); }
    test::Surface &surface(std::size_t index = 0) { return *compositor->window(index); }

    // A window that gets keys, and has them.
    std::unique_ptr<LayerWindow> show_focused(Owner &owner) {
        auto options = bar();
        options.keyboard = KeyboardMode::exclusive;
        auto window = show(owner, options);
        seat().focus(surface());
        settle();
        return window;
    }
    static bool focused(const Owner &owner) {
        const auto last = std::ranges::find_last_if(
            owner.notes, [](const auto &note) { return note.ends_with("focus"); });
        return !last.empty() && last.front() == "focus";
    }
    static std::vector<Kind> kinds(const Owner &owner) {
        std::vector<Kind> result;
        for (const auto &event : owner.pointers) {
            result.push_back(event.kind);
        }
        return result;
    }
};

// Pointer

TEST_F(InputTest, ThePointerEntersMovesClicksAndLeaves) {
    Owner owner;
    const auto window = show(owner, bar());
    seat().enter(surface(), 10.5, 20);
    seat().motion(11.25, 21);
    const auto serial = seat().button(BTN_LEFT, true);
    seat().button(BTN_LEFT, false);
    seat().leave(surface());
    settle();
    ASSERT_EQ(kinds(owner),
              (std::vector{Kind::enter, Kind::move, Kind::press, Kind::release, Kind::leave}));
    EXPECT_DOUBLE_EQ(owner.pointers[0].x, 10.5);
    EXPECT_DOUBLE_EQ(owner.pointers[1].x, 11.25);
    EXPECT_DOUBLE_EQ(owner.pointers[2].x, 11.25);
    EXPECT_DOUBLE_EQ(owner.pointers[2].y, 21);
    EXPECT_EQ(owner.pointers[2].button, unsigned{BTN_LEFT});
    EXPECT_EQ(owner.pointers[2].action.serial, serial);
    EXPECT_NE(owner.pointers[2].action.seat, 0U);
}

TEST_F(InputTest, ScrollingIsPreciseAndArrivesOnce) {
    Owner owner;
    const auto window = show(owner, bar());
    seat().enter(surface(), 1, 1);
    settle();
    owner.pointers.clear();
    auto *pointer = seat().pointers.at(0);
    // A wheel with a fine resolution, tilted at the same time.
    wl_pointer_send_axis_source(pointer, WL_POINTER_AXIS_SOURCE_WHEEL);
    wl_pointer_send_axis_value120(pointer, WL_POINTER_AXIS_VERTICAL_SCROLL, 30);
    wl_pointer_send_axis(pointer, 5, WL_POINTER_AXIS_VERTICAL_SCROLL, wl_fixed_from_double(3.75));
    wl_pointer_send_axis(pointer, 5, WL_POINTER_AXIS_HORIZONTAL_SCROLL, wl_fixed_from_double(-1));
    seat().frame();
    // Fingers on a touchpad, and their end.
    wl_pointer_send_axis_source(pointer, WL_POINTER_AXIS_SOURCE_FINGER);
    wl_pointer_send_axis(pointer, 6, WL_POINTER_AXIS_VERTICAL_SCROLL, wl_fixed_from_double(-2));
    seat().frame();
    wl_pointer_send_axis_source(pointer, WL_POINTER_AXIS_SOURCE_FINGER);
    wl_pointer_send_axis_stop(pointer, 7, WL_POINTER_AXIS_VERTICAL_SCROLL);
    seat().frame();
    settle();
    ASSERT_EQ(owner.pointers.size(), 3U);
    const auto &wheel = owner.pointers[0];
    EXPECT_EQ(wheel.kind, Kind::scroll);
    EXPECT_EQ(wheel.source, PointerEvent::Source::wheel);
    EXPECT_EQ(wheel.wheel_y, 30);
    EXPECT_DOUBLE_EQ(wheel.scroll_y, 3.75);
    EXPECT_DOUBLE_EQ(wheel.scroll_x, -1);
    EXPECT_FALSE(wheel.stopped);
    const auto &finger = owner.pointers[1];
    EXPECT_EQ(finger.source, PointerEvent::Source::finger);
    EXPECT_EQ(finger.wheel_y, 0);
    EXPECT_DOUBLE_EQ(finger.scroll_y, -2);
    EXPECT_TRUE(owner.pointers[2].stopped);
    EXPECT_DOUBLE_EQ(owner.pointers[2].scroll_y, 0);
}

TEST_F(InputTest, OldSeatsScrollInSteps) {
    start({.versions = {{"wl_seat", 5}}});
    Owner owner;
    const auto window = show(owner, bar());
    seat().enter(surface(), 1, 1);
    auto *pointer = seat().pointers.at(0);
    wl_pointer_send_axis_discrete(pointer, WL_POINTER_AXIS_VERTICAL_SCROLL, 1);
    wl_pointer_send_axis(pointer, 5, WL_POINTER_AXIS_VERTICAL_SCROLL, wl_fixed_from_double(15));
    seat().frame();
    settle();
    ASSERT_EQ(owner.pointers.size(), 2U);
    EXPECT_EQ(owner.pointers[1].wheel_y, 120);
}

TEST_F(InputTest, VeryOldSeatsHaveNoPointerFrames) {
    start({.versions = {{"wl_seat", 1}}});
    Owner owner;
    const auto window = show(owner, bar());
    seat().enter(surface(), 1, 1);
    wl_pointer_send_axis(seat().pointers.at(0), 5, WL_POINTER_AXIS_VERTICAL_SCROLL,
                         wl_fixed_from_double(15));
    settle();
    ASSERT_EQ(owner.pointers.size(), 2U);
    EXPECT_DOUBLE_EQ(owner.pointers[1].scroll_y, 15);
}

TEST_F(InputTest, OwnersMayDestroyTheWindowInEveryEvent) {
    for (const auto when :
         {Kind::enter, Kind::move, Kind::press, Kind::release, Kind::scroll, Kind::leave}) {
        Owner owner;
        auto window = show(owner, bar());
        owner.on_pointer = [&](const PointerEvent &event) {
            if (event.kind == when) {
                window.reset();
            }
        };
        auto &target = surface();
        seat().enter(target, 1, 1);
        seat().motion(2, 2);
        seat().button(BTN_LEFT, true);
        seat().button(BTN_LEFT, false);
        wl_pointer_send_axis(seat().pointers.at(0), 5, WL_POINTER_AXIS_VERTICAL_SCROLL, 256);
        seat().frame();
        seat().leave(target);
        settle();
        EXPECT_EQ(window, nullptr);
        EXPECT_EQ(owner.pointers.back().kind, when);
    }
}

TEST_F(InputTest, UsesCursorShapes) {
    Owner owner;
    const auto window = show(owner, bar());
    const auto serial = seat().enter(surface(), 1, 1);
    settle();
    EXPECT_EQ(seat().shape, 1U);
    EXPECT_EQ(seat().shape_serial, serial);
    window->set_cursor(Cursor::pointer);
    settle();
    EXPECT_EQ(seat().shape, 4U);
    window->set_cursor(Cursor::none);
    settle();
    EXPECT_TRUE(seat().cursor_hidden);
    seat().leave(surface());
    settle();
    window->set_cursor(Cursor::zoom_out);
    settle();
    EXPECT_EQ(seat().shape, 4U) << "the pointer is somewhere else";
    seat().enter(surface(), 1, 1);
    settle();
    EXPECT_EQ(seat().shape, 34U);
}

TEST_F(InputTest, DrawsCursorsWithoutThatProtocol) {
    start({.without = {"wp_cursor_shape_manager_v1"}});
    std::string pattern = testing::TempDir() + "minnow-cursors-XXXXXX";
    const std::filesystem::path root = mkdtemp(pattern.data());
    setenv("XCURSOR_PATH", root.c_str(), 1);
    setenv("XCURSOR_THEME", "mine", 1);
    std::filesystem::create_directories(root / "mine/cursors");
    std::vector<std::uint32_t> file{0x72756358, 16, 0x10000, 1,  0xfffd0002, 24, 28, 36,
                                    0xfffd0002, 24, 1,       24, 24,         7,  9,  0};
    file.resize(file.size() + std::size_t{24} * 24, 0xff00ff00);
    std::ofstream(root / "mine/cursors/default", std::ios::binary)
        .write(reinterpret_cast<const char *>(file.data()),
               static_cast<std::streamsize>(file.size() * 4));

    Owner owner;
    const auto window = show(owner, bar());
    window->set_cursor(Cursor::wait); // not in the theme, so it falls back
    seat().enter(surface(), 1, 1);
    settle();
    ASSERT_NE(seat().cursor, nullptr);
    EXPECT_EQ(seat().cursor->pixels, (Size{24, 24}));
    EXPECT_EQ(seat().cursor->pixel(3, 3), 0xff00ff00U);
    EXPECT_EQ(seat().cursor_x, 7);
    EXPECT_EQ(seat().cursor_y, 9);
    // Nothing is kept for it once the pointer is gone.
    seat().leave(surface());
    settle();
    EXPECT_EQ(compositor->surfaces.size(), 1U);
    // Without any theme, the pointer keeps the compositor's cursor.
    std::filesystem::remove_all(root);
    seat().enter(surface(), 1, 1);
    settle();
    EXPECT_EQ(compositor->surfaces.size(), 1U);
    EXPECT_FALSE(lost);
}

TEST_F(InputTest, EventsForClosedWindowsAreIgnored) {
    Owner owner;
    const auto window = show(owner, bar());
    auto &target = surface();
    seat().enter(target, 1, 1);
    settle();
    window->hide();
    // The compositor does not know yet.
    seat().motion(5, 5);
    seat().button(BTN_LEFT, true);
    seat().leave(target);
    seat().enter(target, 1, 1);
    settle();
    EXPECT_EQ(kinds(owner), (std::vector{Kind::enter}));
}

// Touch

TEST_F(InputTest, FollowsSeveralFingers) {
    Owner owner;
    const auto window = show(owner, bar());
    auto *touch = seat().touches.at(0);
    const auto at = [](double value) { return wl_fixed_from_double(value); };
    wl_touch_send_down(touch, 100, 1, surface().resource, 0, at(5), at(6));
    wl_touch_send_down(touch, 101, 1, surface().resource, 7, at(50), at(6));
    wl_touch_send_frame(touch);
    wl_touch_send_motion(touch, 2, 7, at(60), at(7));
    wl_touch_send_up(touch, 102, 3, 7);
    wl_touch_send_up(touch, 103, 3, 99); // was never there
    wl_touch_send_motion(touch, 4, 99, 0, 0);
    wl_touch_send_frame(touch);
    settle();
    ASSERT_EQ(owner.touches.size(), 4U);
    EXPECT_EQ(owner.touches[0].action.serial, 100U);
    EXPECT_EQ(owner.touches[2].kind, TouchEvent::Kind::move);
    EXPECT_EQ(owner.touches[2].id, 7);
    EXPECT_EQ(owner.touches[3].kind, TouchEvent::Kind::up);
    EXPECT_DOUBLE_EQ(owner.touches[3].x, 60);
    wl_touch_send_down(touch, 104, 1, surface().resource, 1, at(5), at(6));
    wl_touch_send_cancel(touch);
    settle();
    ASSERT_EQ(owner.touches.size(), 6U) << "one cancel is enough for both fingers";
    EXPECT_EQ(owner.touches[5].kind, TouchEvent::Kind::cancel);
}

TEST_F(InputTest, OwnersMayDestroyTheWindowWhileItIsTouched) {
    for (const auto when : {TouchEvent::Kind::down, TouchEvent::Kind::move, TouchEvent::Kind::up,
                            TouchEvent::Kind::cancel}) {
        Owner owner;
        auto window = show(owner, bar());
        owner.on_touch = [&](const TouchEvent &event) {
            if (event.kind == when) {
                window.reset();
            }
        };
        auto *touch = seat().touches.at(0);
        wl_touch_send_down(touch, 1, 1, surface().resource, 0, 0, 0);
        wl_touch_send_down(touch, 1, 1, surface().resource, 1, 0, 0);
        wl_touch_send_motion(touch, 1, 0, 256, 0);
        wl_touch_send_up(touch, 1, 1, 0);
        wl_touch_send_cancel(touch);
        settle();
        EXPECT_EQ(window, nullptr);
    }
}

// Keyboard

TEST_F(InputTest, KeyboardsAreOnlyUsedWhenAWindowWantsKeys) {
    Owner owner;
    const auto window = show(owner, bar());
    EXPECT_TRUE(seat().keyboards.empty());
    EXPECT_TRUE(seat().text_inputs.empty());
    auto options = window->options();
    options.keyboard = KeyboardMode::on_demand;
    EXPECT_TRUE(window->change(options));
    settle();
    EXPECT_EQ(seat().keyboards.size(), 1U);
    EXPECT_EQ(seat().text_inputs.size(), 1U);
    window->hide();
    settle();
    EXPECT_TRUE(seat().keyboards.empty());
    EXPECT_TRUE(seat().text_inputs.empty());
}

TEST_F(InputTest, KeysHaveTextAndMeaning) {
    Owner owner;
    const auto window = show_focused(owner);
    EXPECT_EQ(owner.notes.back(), "focus");
    const auto serial = seat().key(KEY_A, true);
    seat().key(KEY_A, false);
    seat().modifiers(4); // Control
    seat().key(KEY_C, true);
    seat().key(KEY_C, false);
    settle();
    ASSERT_EQ(owner.keys.size(), 4U);
    EXPECT_TRUE(owner.keys[0].pressed);
    EXPECT_FALSE(owner.keys[0].repeated);
    EXPECT_EQ(owner.keys[0].key, unsigned{KEY_A});
    EXPECT_EQ(owner.keys[0].action.serial, serial);
    EXPECT_EQ(owner.texts, (std::vector<std::string>{"a", "", "", ""}));
    EXPECT_FALSE(owner.keys[1].pressed);
    EXPECT_EQ(owner.keys[2].shortcut, unsigned{XKB_KEY_c});
    EXPECT_TRUE(owner.keys[2].modifiers.control);
    seat().unfocus(surface());
    settle();
    EXPECT_EQ(owner.notes.back(), "no focus");
}

TEST_F(InputTest, CapsLockAndTheLayoutAreKnownWithoutAKey) {
    seat().keymap = keymap("us,de");
    Owner owner;
    const auto window = show_focused(owner);
    seat().modifiers(0);
    settle();
    ASSERT_EQ(owner.states.size(), 1U);
    EXPECT_EQ(owner.states[0], (KeyboardState{.layout = "English (US)", .layouts = 2}));
    seat().modifiers(1); // Shift is no news
    seat().modifiers(0);
    settle();
    EXPECT_EQ(owner.states.size(), 1U);
    seat().modifiers(0, 2);
    settle();
    ASSERT_EQ(owner.states.size(), 2U);
    EXPECT_TRUE(owner.states[1].caps_lock);
    seat().modifiers(0, 0, 1);
    settle();
    ASSERT_EQ(owner.states.size(), 3U);
    EXPECT_EQ(owner.states[2], (KeyboardState{.layout = "German", .layouts = 2}));
    // Comes again with the focus, because another window may have it now.
    seat().unfocus(surface());
    settle();
    owner.states.clear();
    seat().focus(surface());
    seat().modifiers(0, 0, 1);
    settle();
    ASSERT_FALSE(owner.states.empty());
    EXPECT_EQ(owner.states.back().layout, "German");
}

TEST_F(InputTest, LockWindowsTakeDeadKeysButNoInputMethod) {
    seat().keymap = keymap("us(intl)");
    const auto lock = std::move(*SessionLock::request(*connection, {}));
    Owner owner;
    LockWindow window(*lock, "TEST-1", owner);
    owner.window = &window;
    EXPECT_TRUE(window.show());
    settle();
    seat().focus(surface());
    seat().modifiers(0);
    seat().text_enter(surface());
    for (const auto key : {KEY_APOSTROPHE, KEY_E}) {
        seat().key(static_cast<std::uint32_t>(key), true);
        seat().key(static_cast<std::uint32_t>(key), false);
    }
    settle();
    EXPECT_EQ(owner.texts, (std::vector<std::string>{"", "", "é", ""}));
    EXPECT_FALSE(seat().text.enabled);
}

TEST_F(InputTest, OwnersMayDestroyTheWindowWhenTheLayoutChanges) {
    Owner owner;
    auto window = show_focused(owner);
    owner.on_state = [&](const KeyboardState &) { window.reset(); };
    seat().modifiers(0, 2);
    settle();
    EXPECT_EQ(window, nullptr);
}

TEST_F(InputTest, HeldKeysRepeatUntilReleased) {
    seat().repeat_rate = 100;
    seat().repeat_delay = 100;
    Owner owner;
    const auto window = show_focused(owner);
    std::vector<Loop::Clock::time_point> times;
    owner.on_key = [&](const KeyEvent &) { times.push_back(Loop::Clock::now()); };
    seat().key(KEY_A, true);
    until([&] { return owner.keys.size() >= 4; });
    EXPECT_GE(times[1] - times[0], 95ms);
    EXPECT_GE(times[3] - times[1], 19ms);
    EXPECT_TRUE(owner.keys[2].pressed);
    EXPECT_TRUE(owner.keys[2].repeated);
    EXPECT_EQ(owner.texts[3], "a");
    seat().key(KEY_A, false);
    settle();
    const auto count = owner.keys.size();
    EXPECT_FALSE(owner.keys.back().pressed);
    // Not a single wakeup is left.
    loop->turn(0ms);
    const auto before = Loop::Clock::now();
    loop->turn(150ms);
    EXPECT_GE(Loop::Clock::now() - before, 150ms);
    EXPECT_EQ(owner.keys.size(), count);
}

TEST_F(InputTest, RepeatStopsWithTheFocusAndOtherKeys) {
    seat().repeat_rate = 1000;
    seat().repeat_delay = 1;
    Owner owner;
    auto window = show_focused(owner);
    const auto quiet = [&] {
        settle();
        const auto count = owner.keys.size();
        loop->turn(30ms);
        loop->turn(30ms);
        return owner.keys.size() == count;
    };
    seat().key(KEY_A, true);
    seat().key(KEY_B, true);
    seat().key(KEY_A, false); // B is still held
    settle();
    const auto count = owner.keys.size();
    until([&] { return owner.keys.size() > count + 2; });
    EXPECT_EQ(owner.keys.back().key, unsigned{KEY_B});
    seat().unfocus(surface());
    EXPECT_TRUE(quiet());
    seat().focus(surface());
    settle();
    seat().key(KEY_LEFTSHIFT, true);
    EXPECT_TRUE(quiet()) << "modifiers do not repeat";
    seat().key(KEY_A, true);
    settle();
    wl_keyboard_send_repeat_info(seat().keyboards.at(0), 0, 100);
    EXPECT_TRUE(quiet());
    wl_keyboard_send_repeat_info(seat().keyboards.at(0), -5, -100);
    seat().key(KEY_A, true);
    EXPECT_TRUE(quiet());
    wl_keyboard_send_repeat_info(seat().keyboards.at(0), 1000, 1);
    // The owner closes the window from a repeated key.
    owner.on_key = [&](const KeyEvent &event) {
        if (event.repeated) {
            window.reset();
        }
    };
    seat().key(KEY_A, true);
    until([&] { return window == nullptr; });
    settle();
}

TEST_F(InputTest, OwnersMayDestroyTheWindowWhenItsFocusChanges) {
    for (const bool focused : {true, false}) {
        Owner owner, other;
        auto options = bar();
        options.keyboard = KeyboardMode::exclusive;
        auto window = show(owner, options);
        const auto second = show(other, options);
        owner.on_focus = [&](bool now) {
            if (now == focused) {
                window.reset();
            }
        };
        auto &target = surface();
        seat().focus(target);
        settle();
        if (!focused) {
            seat().unfocus(target);
            seat().focus(surface(1));
            settle();
            EXPECT_EQ(other.notes.back(), "focus");
        }
        settle();
        EXPECT_EQ(window, nullptr);
    }
}

// change() takes the keyboard away from its own window.
TEST_F(InputTest, OwnersMayCloseAWindowThatGivesUpTheKeyboard) {
    for (const bool destroys : {false, true}) {
        Owner owner;
        auto window = show_focused(owner);
        owner.on_focus = [&](bool focused) {
            if (!focused) {
                if (destroys) {
                    window.reset();
                } else {
                    window->hide();
                }
            }
        };
        auto options = window->options();
        options.keyboard = KeyboardMode::none;
        EXPECT_TRUE(window->change(options));
        EXPECT_TRUE(window->visible()) << "the owner was told in the middle of the call";
        settle();
        EXPECT_EQ(owner.notes.back(), "no focus");
        EXPECT_EQ(compositor->window_count(), 0U);
    }
}

TEST_F(InputTest, HidingAWindowNeverCallsTheOwnerOfAnother) {
    Owner owner, other, menu_owner;
    const auto window = show_focused(owner);
    const auto second = show(other, bar());
    // The compositor gives the keyboard to a window that never asked for it.
    seat().unfocus(surface());
    seat().focus(surface(1));
    settle();
    Popup menu(*window, menu_owner, {.size = {10, 10}, .anchor = {0, 0, 10, 10}});
    menu_owner.window = &menu;
    bool hiding = false;
    int told = 0;
    other.on_focus = [&](bool) {
        EXPECT_FALSE(hiding);
        EXPECT_FALSE(menu.show());
        ++told;
    };
    hiding = true;
    window->hide();
    hiding = false;
    settle();
    EXPECT_EQ(told, 1);
    EXPECT_FALSE(menu.visible());
}

// Sway and niri send the keys of a menu to its bar.
TEST_F(InputTest, PopupsGetTheKeysOfTheirWindow) {
    Owner owner, menu_owner, submenu_owner, tooltip_owner;
    const auto window = show(owner, bar());
    const Popup::Options options{.size = {10, 10}, .anchor = {0, 0, 10, 10}, .keyboard = true};
    Popup menu(*window, menu_owner, options);
    menu_owner.window = &menu;
    EXPECT_TRUE(menu.show());
    until([&] { return surface().layer.keyboard == 1; });
    EXPECT_EQ(compositor->window_count(), 1U) << "a grab would keep the keyboard away";
    seat().focus(surface());
    settle();
    EXPECT_EQ(compositor->window_count(), 2U);
    EXPECT_TRUE(focused(menu_owner));
    EXPECT_TRUE(owner.keys.empty());
    seat().key(KEY_A, true);
    seat().key(KEY_A, false);
    seat().modifiers(1); // Shift, which stays down
    settle();
    EXPECT_EQ(menu_owner.texts, (std::vector<std::string>{"a", ""}));

    Popup submenu(menu, submenu_owner, options), tooltip(submenu, tooltip_owner, {.size = {5, 5}});
    submenu_owner.window = &submenu;
    tooltip_owner.window = &tooltip;
    EXPECT_TRUE(submenu.show());
    EXPECT_TRUE(tooltip.show());
    settle();
    EXPECT_FALSE(focused(menu_owner));
    EXPECT_TRUE(focused(submenu_owner));
    seat().key(KEY_B, true);
    settle();
    EXPECT_EQ(submenu_owner.texts, (std::vector<std::string>{"B"}));
    submenu.hide();
    seat().key(KEY_B, false); // the same turn: nothing gets lost
    settle();
    EXPECT_TRUE(focused(menu_owner));
    EXPECT_EQ(menu_owner.keys.size(), 3U);
    EXPECT_EQ(surface().layer.keyboard, 1U);

    menu.hide();
    settle();
    EXPECT_EQ(surface().layer.keyboard, 0U);
    EXPECT_FALSE(focused(owner)) << "it never asked for keys itself";
    seat().key(KEY_C, true);
    settle();
    EXPECT_TRUE(owner.keys.empty());
    EXPECT_EQ(submenu_owner.keys.size() + tooltip_owner.keys.size(), 1U);
}

// labwc and Seaside send them to the menu itself.
TEST_F(InputTest, KeysOfAPopupArriveOnce) {
    Owner owner, menu_owner;
    const auto window = show(owner, bar());
    Popup menu(*window, menu_owner, {.size = {10, 10}, .anchor = {0, 0, 10, 10}, .keyboard = true});
    menu_owner.window = &menu;
    EXPECT_TRUE(menu.show());
    settle();
    seat().focus(surface());
    seat().unfocus(surface());
    seat().focus(surface(1));
    seat().key(KEY_A, true);
    seat().key(KEY_A, false);
    settle();
    EXPECT_EQ(menu_owner.texts, (std::vector<std::string>{"a", ""}));
    EXPECT_TRUE(owner.keys.empty());
    EXPECT_FALSE(std::ranges::contains(owner.notes, "focus"));
    EXPECT_EQ(std::ranges::count(menu_owner.notes, "focus"), 1);
    EXPECT_FALSE(std::ranges::contains(menu_owner.notes, "no focus"));
    // Gone and back again is something else.
    seat().unfocus(surface(1));
    seat().focus(surface(1));
    settle();
    EXPECT_EQ(std::ranges::count(menu_owner.notes, "no focus"), 1);
    EXPECT_TRUE(focused(menu_owner));
}

TEST_F(InputTest, AMenuOnlyAsksForAKeyboardThatIsNotThere) {
    Owner owner, first_owner, second_owner;
    auto options = bar();
    options.keyboard = KeyboardMode::on_demand;
    const auto window = show(owner, options);
    Popup first(*window, first_owner,
                {.size = {10, 10}, .anchor = {0, 0, 10, 10}, .keyboard = true});
    Popup second(*window, second_owner, first.options());
    first_owner.window = &first;
    second_owner.window = &second;
    seat().focus(surface());
    settle();
    EXPECT_TRUE(first.show());
    settle();
    EXPECT_EQ(surface().layer.keyboard, 2U);
    first.hide();
    seat().unfocus(surface());
    settle();
    EXPECT_TRUE(first.show());
    settle();
    EXPECT_EQ(surface().layer.keyboard, 1U);
    seat().focus(surface());
    settle();
    // One menu takes the place of another.
    const int commits = surface().commits;
    first.hide();
    EXPECT_TRUE(second.show());
    settle();
    EXPECT_EQ(surface().commits, commits);
    EXPECT_EQ(surface().layer.keyboard, 1U);
    EXPECT_TRUE(focused(second_owner));
    // It may change its mind.
    auto without = second.options();
    without.keyboard = false;
    EXPECT_TRUE(second.change(without));
    settle();
    EXPECT_EQ(surface().layer.keyboard, 2U);
    EXPECT_FALSE(focused(second_owner));
    EXPECT_TRUE(focused(owner));
}

// The compositor needs a moment to take the keyboard away again.
TEST_F(InputTest, AMenuAsksAgainWhileTheKeyboardIsOnItsWayBack) {
    Owner owner, first_owner, second_owner;
    const auto window = show(owner, bar());
    auto wanting = bar();
    wanting.keyboard = KeyboardMode::on_demand;
    Owner panel_owner;
    const auto panel = show(panel_owner, wanting); // so that Minnow keeps listening for keys
    Popup first(*window, first_owner,
                {.size = {10, 10}, .anchor = {0, 0, 10, 10}, .keyboard = true});
    Popup second(*window, second_owner, first.options());
    first_owner.window = &first;
    second_owner.window = &second;
    EXPECT_TRUE(first.show());
    settle();
    seat().focus(surface());
    settle();
    first.hide();
    settle();
    EXPECT_EQ(surface().layer.keyboard, 0U);
    EXPECT_TRUE(second.show());
    settle();
    EXPECT_EQ(surface().layer.keyboard, 1U);
}

TEST_F(InputTest, AMenuMayChangeItsMindBeforeItAppears) {
    Owner owner, menu_owner;
    const auto window = show(owner, bar());
    Popup menu(*window, menu_owner, {.size = {10, 10}, .anchor = {0, 0, 10, 10}, .keyboard = true});
    menu_owner.window = &menu;
    EXPECT_TRUE(menu.show());
    until([&] { return surface().layer.keyboard == 1; });
    ASSERT_EQ(compositor->window_count(), 1U);
    auto without = menu.options();
    without.keyboard = false;
    EXPECT_TRUE(menu.change(without));
    settle();
    EXPECT_EQ(compositor->window_count(), 2U);
    EXPECT_EQ(surface().layer.keyboard, 0U);
}

TEST_F(InputTest, AHeldKeyDoesNotRepeatInAnotherPopup) {
    seat().repeat_rate = 1000;
    seat().repeat_delay = 1;
    Owner owner, menu_owner;
    const auto window = show_focused(owner);
    Popup menu(*window, menu_owner, {.size = {10, 10}, .anchor = {0, 0, 10, 10}, .keyboard = true});
    menu_owner.window = &menu;
    EXPECT_TRUE(menu.show());
    settle();
    seat().key(KEY_A, true);
    until([&] { return menu_owner.keys.size() > 3; });
    EXPECT_TRUE(menu_owner.keys.back().repeated);
    menu.hide();
    settle();
    loop->turn(30ms);
    loop->turn(30ms);
    EXPECT_TRUE(owner.keys.empty());
}

TEST_F(InputTest, ShadowsDoNotMoveTheCursorOfAnInputMethod) {
    Owner owner, menu_owner, submenu_owner;
    const auto window = show_focused(owner);
    seat().text_enter(surface());
    settle();
    Popup menu(*window, menu_owner,
               {.size = {10, 10}, .anchor = {100, 0, 10, 30}, .offset_y = 4, .keyboard = true});
    menu_owner.window = &menu;
    auto options = menu.options();
    options.around = {.top = 6, .right = 1, .bottom = 1, .left = 5};
    EXPECT_TRUE(menu.change(options));
    // It counts from the corner of the shadow, like everything in a window.
    menu.set_text_field(TextField{.text = "menu", .cursor = 4, .cursor_area = {6, 8, 1, 20}});
    EXPECT_TRUE(menu.show());
    settle();
    const auto &text = seat().text;
    EXPECT_EQ(text.area, (Area{101, 36, 1, 20}));

    Popup submenu(menu, submenu_owner, {.size = {10, 10}, .anchor = {5, 6, 10, 10}});
    submenu_owner.window = &submenu;
    options = submenu.options();
    options.keyboard = true;
    options.around = {.top = 2, .right = 0, .bottom = 0, .left = 3};
    EXPECT_TRUE(submenu.change(options));
    submenu.set_text_field(TextField{.text = "more", .cursor = 4, .cursor_area = {4, 4, 1, 20}});
    EXPECT_TRUE(submenu.show());
    settle();
    EXPECT_EQ(text.surrounding, "more");
    EXPECT_EQ(text.area, (Area{101, 46, 1, 20}));
    // The same if the compositor gives the input method to the first menu.
    seat().text_leave(surface());
    seat().text_enter(surface(1));
    settle();
    EXPECT_EQ(text.area, (Area{6, 18, 1, 20}));
}

// Or the old picture would be in a new place for a moment.
TEST_F(InputTest, ABarAsksForTheKeyboardTogetherWithItsNewShadow) {
    Owner owner, menu_owner;
    const auto window = show(owner, bar());
    Popup menu(*window, menu_owner, {.size = {10, 10}, .anchor = {0, 0, 10, 10}, .keyboard = true});
    menu_owner.window = &menu;
    const auto grow = [&, &panel = dynamic_cast<LayerWindow &>(*window)] {
        auto options = panel.options();
        options.around.bottom += 7;
        EXPECT_TRUE(panel.change(options));
    };
    int commits = surface().commits;
    grow();
    settle();
    const int usual = surface().commits - commits;
    commits = surface().commits;
    grow();
    EXPECT_TRUE(menu.show());
    settle();
    EXPECT_EQ(surface().commits - commits, usual);
    EXPECT_EQ(surface().layer.keyboard, 1U);
    EXPECT_EQ(compositor->window_count(), 2U);
}

TEST_F(InputTest, InputMethodsWorkInAPopupOfTheirWindow) {
    Owner owner, menu_owner;
    const auto window = show_focused(owner);
    seat().text_enter(surface());
    window->set_text_field(TextField{.text = "bar", .cursor = 3, .cursor_area = {1, 2, 1, 20}});
    settle();
    zwp_text_input_v3_send_preedit_string(seat().text_inputs.at(0), "x", 0, 1);
    seat().text_done(seat().text.commits);
    settle();
    Popup menu(*window, menu_owner,
               {.size = {10, 10}, .anchor = {100, 0, 10, 30}, .offset_y = 4, .keyboard = true});
    menu_owner.window = &menu;
    menu.set_text_field(TextField{.text = "menu", .cursor = 4, .cursor_area = {1, 2, 1, 20}});
    EXPECT_TRUE(menu.show());
    settle();
    const auto &text = seat().text;
    EXPECT_TRUE(text.enabled);
    EXPECT_EQ(text.surrounding, "menu");
    EXPECT_EQ(text.area, (Area{101, 36, 1, 20})) << "counts from the bar";
    ASSERT_FALSE(owner.edits.empty());
    EXPECT_EQ(owner.edits.back(), "-0/0 + [] 0..0") << "the unfinished text goes away";
    zwp_text_input_v3_send_commit_string(seat().text_inputs.at(0), "é");
    seat().text_done(text.commits);
    settle();
    ASSERT_EQ(menu_owner.edits.size(), 1U);
    EXPECT_EQ(menu_owner.edits.back(), "-0/0 +é [] 0..0");
    menu.hide();
    settle();
    EXPECT_TRUE(text.enabled);
    EXPECT_EQ(text.surrounding, "bar");
    EXPECT_EQ(text.area, (Area{1, 2, 1, 20}));
}

TEST_F(InputTest, AWrongLayoutIsReportedAndKeysStillArrive) {
    Owner owner;
    auto window = show_focused(owner);
    seat().keymap = "nonsense";
    const Fd nothing(open("/dev/null", O_RDONLY | O_CLOEXEC));
    wl_keyboard_send_keymap(seat().keyboards.at(0), 1, nothing.get(), 100);
    seat().key(KEY_A, true);
    settle();
    ASSERT_EQ(owner.keys.size(), 1U);
    EXPECT_EQ(owner.keys[0].key, unsigned{KEY_A});
    EXPECT_EQ(owner.texts[0], "");
    ASSERT_EQ(problems.size(), 1U);
    EXPECT_NE(problems[0].find("keyboard layout"), std::string::npos);
    expected_problems = problems;
    // Larger than any real one, and larger than its file.
    wl_keyboard_send_keymap(seat().keyboards.at(0), 1, nothing.get(), UINT32_MAX);
    wl_keyboard_send_keymap(seat().keyboards.at(0), 0, nothing.get(), 10);
    seat().key(KEY_A, true);
    settle();
    EXPECT_EQ(owner.keys.size(), 2U);
}

TEST_F(InputTest, ALayoutShorterThanAnnouncedIsReported) {
    Owner owner;
    const auto window = show_focused(owner);
    const auto map = keymap("us");
    for (const std::size_t length : {std::size_t{0}, std::size_t{4096}, map.size()}) {
        const Fd fd(memfd_create("keymap", MFD_CLOEXEC));
        ASSERT_EQ(write(fd.get(), map.data(), length), static_cast<ssize_t>(length));
        wl_keyboard_send_keymap(seat().keyboards.at(0), 1, fd.get(),
                                static_cast<std::uint32_t>(map.size() + 8192));
        seat().key(KEY_A, true);
        seat().key(KEY_A, false);
        settle();
        expected_problems.emplace_back(
            "The compositor has sent only a part of the keyboard layout");
        EXPECT_EQ(problems, expected_problems);
    }
    EXPECT_EQ(owner.keys.size(), 6U) << "keys still arrive";
}

TEST_F(InputTest, TheLayoutChangesWhileTheWindowHasTheFocus) {
    Owner owner;
    const auto window = show_focused(owner);
    const auto german = keymap("de");
    const Fd fd(memfd_create("keymap", MFD_CLOEXEC));
    ASSERT_EQ(write(fd.get(), german.c_str(), german.size() + 1),
              static_cast<ssize_t>(german.size() + 1));
    wl_keyboard_send_keymap(seat().keyboards.at(0), 1, fd.get(),
                            static_cast<std::uint32_t>(german.size() + 1));
    seat().key(KEY_Y, true);
    settle();
    EXPECT_EQ(owner.texts.back(), "z");
}

// Several seats, and seats that go

TEST_F(InputTest, SeveralSeatsShareAWindow) {
    auto &second = compositor->add_seat(WL_SEAT_CAPABILITY_POINTER | WL_SEAT_CAPABILITY_KEYBOARD);
    second.keymap = keymap("de");
    settle();
    Owner owner;
    const auto window = show_focused(owner);
    second.focus(surface());
    settle();
    EXPECT_EQ(std::ranges::count(owner.notes, "focus"), 1);
    seat().key(KEY_Y, true);
    seat().key(KEY_Y, false);
    second.key(KEY_Y, true);
    second.key(KEY_Y, false);
    settle();
    ASSERT_EQ(owner.texts.size(), 4U);
    EXPECT_EQ(owner.texts[0], "y");
    EXPECT_EQ(owner.texts[2], "z");
    EXPECT_NE(owner.keys[0].action.seat, owner.keys[2].action.seat);
    seat().unfocus(surface());
    settle();
    EXPECT_EQ(owner.notes.back(), "focus") << "the other one is still there";
    seat().enter(surface(), 1, 1);
    second.enter(surface(), 2, 2);
    settle();
    compositor->remove_seat(second);
    settle();
    EXPECT_EQ(owner.notes.back(), "no focus");
    EXPECT_EQ(owner.pointers.back().kind, Kind::leave);
    seat().motion(9, 9);
    settle();
    EXPECT_DOUBLE_EQ(owner.pointers.back().x, 9);
}

TEST_F(InputTest, DevicesComeAndGo) {
    Owner owner;
    const auto window = show_focused(owner);
    seat().enter(surface(), 1, 1);
    wl_touch_send_down(seat().touches.at(0), 1, 1, surface().resource, 0, 0, 0);
    settle();
    std::vector<bool> keyboards;
    const auto listener = connection->on_keyboard_changed.listen(
        [&] { keyboards.push_back(connection->has_keyboard()); });
    EXPECT_TRUE(connection->has_keyboard());
    seat().set_capabilities(0);
    settle();
    EXPECT_EQ(owner.pointers.back().kind, Kind::leave);
    EXPECT_EQ(owner.touches.back().kind, TouchEvent::Kind::cancel);
    EXPECT_EQ(owner.notes.back(), "no focus");
    EXPECT_TRUE(seat().pointers.empty() && seat().keyboards.empty() && seat().touches.empty());
    seat().set_capabilities(WL_SEAT_CAPABILITY_POINTER | WL_SEAT_CAPABILITY_KEYBOARD);
    settle();
    seat().set_capabilities(WL_SEAT_CAPABILITY_KEYBOARD);
    seat().set_capabilities(WL_SEAT_CAPABILITY_POINTER | WL_SEAT_CAPABILITY_KEYBOARD);
    settle();
    EXPECT_EQ(keyboards, (std::vector{false, true}));
    EXPECT_EQ(seat().pointers.size(), 1U);
    EXPECT_EQ(seat().keyboards.size(), 1U);
    seat().focus(surface());
    seat().key(KEY_A, true);
    settle();
    EXPECT_EQ(owner.texts.back(), "a");
}

TEST_F(InputTest, OwnersMayDestroyTheWindowWhenTheSeatGoes) {
    Owner owner;
    auto window = show_focused(owner);
    seat().enter(surface(), 1, 1);
    settle();
    owner.on_pointer = [&](const PointerEvent &) { window.reset(); };
    compositor->remove_seat(seat());
    settle();
    EXPECT_EQ(window, nullptr);
    EXPECT_FALSE(lost);
}

// Requests for the old seat are on their way when the compositor takes it away.
TEST_F(InputTest, ASeatMayGoWhileItIsUsed) {
    Owner owner;
    const auto window = show_focused(owner);
    seat().enter(surface(), 1, 1);
    seat().text_enter(surface());
    settle();
    window->set_text_field(TextField{.text = "abc", .cursor = 1});
    window->set_cursor(Cursor::text);
    compositor->remove_seat(seat());
    settle();
    EXPECT_FALSE(lost);
    EXPECT_EQ(owner.notes.back(), "no focus");
    // Another one takes its place.
    auto &next = compositor->add_seat(WL_SEAT_CAPABILITY_POINTER | WL_SEAT_CAPABILITY_KEYBOARD);
    next.keymap = keymap("us");
    settle();
    next.focus(surface());
    next.key(KEY_A, true);
    settle();
    ASSERT_FALSE(owner.texts.empty());
    EXPECT_EQ(owner.texts.back(), "a");
}

// Input methods

TEST_F(InputTest, InputMethodsKnowTheTextField) {
    Owner owner;
    const auto window = show_focused(owner);
    seat().text_enter(surface());
    settle();
    EXPECT_FALSE(seat().text.enabled);
    window->set_text_field(TextField{.purpose = TextField::Purpose::url,
                                     .multiline = true,
                                     .text = "héllo",
                                     .cursor = 6,
                                     .selection = 3,
                                     .cursor_area = {10, 5, 1, 20}});
    settle();
    const auto &text = seat().text;
    EXPECT_TRUE(text.enabled);
    EXPECT_EQ(text.surrounding, "héllo");
    EXPECT_EQ(text.cursor, 6);
    EXPECT_EQ(text.anchor, 3);
    EXPECT_EQ(text.purpose, 5U);
    EXPECT_EQ(text.hint, 0x200U);
    EXPECT_EQ(text.area, (Area{10, 5, 1, 20}));
    EXPECT_EQ(text.commits, 1U);
    // The same again is not sent.
    window->set_text_field(TextField{.purpose = TextField::Purpose::url,
                                     .multiline = true,
                                     .text = "héllo",
                                     .cursor = 6,
                                     .selection = 3,
                                     .cursor_area = {10, 5, 1, 20}});
    settle();
    EXPECT_EQ(text.commits, 1U);
    window->set_text_field(std::nullopt);
    settle();
    EXPECT_FALSE(text.enabled);
    EXPECT_EQ(seat().text_requests,
              (std::vector<std::string>{"enable", "commit", "disable", "commit"}));
}

TEST_F(InputTest, PasswordsAreNeverSent) {
    Owner owner;
    const auto window = show_focused(owner);
    seat().text_enter(surface());
    window->set_text_field(
        TextField{.purpose = TextField::Purpose::password, .text = "secret", .cursor = 6});
    settle();
    EXPECT_TRUE(seat().text.enabled);
    EXPECT_EQ(seat().text.surrounding, "");
    EXPECT_EQ(seat().text.purpose, 8U);
    EXPECT_EQ(seat().text.hint, 0xc0U);
}

TEST_F(InputTest, InputMethodsChangeTheText) {
    Owner owner;
    const auto window = show_focused(owner);
    TextField field{.text = "ab", .cursor = 2, .selection = 2};
    window->set_text_field(field);
    seat().text_enter(surface());
    settle();
    auto *input = seat().text_inputs.at(0);
    zwp_text_input_v3_send_preedit_string(input, "ni", 0, 2);
    seat().text_done(1);
    settle();
    ASSERT_EQ(owner.edits.size(), 1U);
    EXPECT_EQ(owner.edits[0], "-0/0 + [ni] 0..2");
    // The field changes in the answer, and so the change is said to come from
    // the input method.
    owner.on_edit = [&](const TextEdit &) {
        field.text = "a你";
        field.cursor = field.selection = 4;
        window->set_text_field(field);
    };
    zwp_text_input_v3_send_delete_surrounding_text(input, 1, 0);
    zwp_text_input_v3_send_commit_string(input, "你");
    seat().text_done(1);
    settle();
    ASSERT_EQ(owner.edits.size(), 2U);
    EXPECT_EQ(owner.edits[1], "-1/0 +你 [] 0..0");
    EXPECT_EQ(seat().text.surrounding, "a你");
    EXPECT_EQ(seat().text.cause, 0U);
    EXPECT_EQ(seat().text.commits, 2U);
    // An empty done says nothing.
    seat().text_done(2);
    settle();
    EXPECT_EQ(owner.edits.size(), 2U);
}

TEST_F(InputTest, WaitsForInputMethodsThatLagBehind) {
    Owner owner;
    const auto window = show_focused(owner);
    TextField field{.text = "a", .cursor = 1, .selection = 1};
    window->set_text_field(field);
    seat().text_enter(surface());
    settle();
    owner.on_edit = [&](const TextEdit &edit) {
        field.text += edit.insert;
        window->set_text_field(field);
    };
    auto *input = seat().text_inputs.at(0);
    zwp_text_input_v3_send_commit_string(input, "b");
    seat().text_done(0); // it has not seen the first commit
    settle();
    EXPECT_EQ(field.text, "ab");
    EXPECT_EQ(seat().text.surrounding, "a");
    zwp_text_input_v3_send_commit_string(input, "c");
    seat().text_done(1);
    settle();
    EXPECT_EQ(seat().text.surrounding, "abc");
}

TEST_F(InputTest, UnfinishedTextGoesAwayWithTheInputMethod) {
    Owner owner;
    auto window = show_focused(owner);
    window->set_text_field(TextField{});
    seat().text_enter(surface());
    settle();
    auto *input = seat().text_inputs.at(0);
    // Offsets in the middle of a character are not passed on.
    zwp_text_input_v3_send_preedit_string(input, "你", 1, 3);
    seat().text_done(1);
    zwp_text_input_v3_send_preedit_string(input, "你", -1, -1);
    seat().text_done(1);
    seat().text_leave(surface());
    settle();
    EXPECT_EQ(owner.edits, (std::vector<std::string>{"-0/0 + [你] -1..-1", "-0/0 + [你] -1..-1",
                                                     "-0/0 + [] 0..0"}));
    // The owner closes the window in the middle of an edit.
    seat().text_enter(surface());
    settle();
    owner.on_edit = [&](const TextEdit &) { window.reset(); };
    zwp_text_input_v3_send_commit_string(input, "x");
    seat().text_done(2);
    settle();
    EXPECT_EQ(window, nullptr);
}

TEST(Excerpt, KeepsTheCursorInLongText) {
    std::mt19937 random(3);
    std::string text;
    while (text.size() < 30000) {
        text += random() % 3 == 0 ? "ä" : random() % 3 == 0 ? "😀" : "x";
    }
    const auto start_of_character = [](const std::string &in, int offset) {
        return offset == static_cast<int>(in.size()) ||
               (static_cast<unsigned char>(in.at(static_cast<std::size_t>(offset))) & 0xc0) != 0x80;
    };
    for (int round = 0; round < 3000; ++round) {
        const TextField field{.text = text,
                              .cursor = static_cast<int>(random() % 40000) - 5000,
                              .selection = static_cast<int>(random() % 40000) - 5000};
        const auto [part, cursor, selection] = excerpt(field);
        ASSERT_LE(part.size(), 4000U);
        ASSERT_GE(part.size(), 3990U);
        for (const int offset : {cursor, selection}) {
            ASSERT_GE(offset, 0);
            ASSERT_LE(offset, static_cast<int>(part.size()));
            ASSERT_TRUE(start_of_character(part, offset));
        }
        ASSERT_TRUE(start_of_character(part, 0));
        ASSERT_NE(text.find(part), std::string::npos);
    }
    const auto [part, cursor, selection] = excerpt({.text = "aäb", .cursor = 2, .selection = 99});
    EXPECT_EQ(part, "aäb");
    EXPECT_EQ(cursor, 1);
    EXPECT_EQ(selection, 4);
}

} // namespace
} // namespace minnow::wayland
