#include "wayland/keyboard.hpp"

#include "base/limits.hpp"
#include "wayland/internal.hpp"

#include <array>
#include <cstdlib>
#include <xkbcommon/xkbcommon-compose.h>
#include <xkbcommon/xkbcommon.h>

namespace minnow::wayland {
namespace {

// Wayland sends the codes of the kernel, XKB counts from 8.
xkb_keycode_t code_of(std::uint32_t key) noexcept {
    return key + 8;
}

bool latin(xkb_keysym_t symbol) noexcept {
    const auto character = xkb_keysym_to_utf32(symbol);
    return character > 0x20 && character < 0x7f;
}

} // namespace

void Keyboard::Free::operator()(xkb_context *context) const noexcept {
    xkb_context_unref(context);
}
void Keyboard::Free::operator()(xkb_keymap *keymap) const noexcept {
    xkb_keymap_unref(keymap);
}
void Keyboard::Free::operator()(xkb_state *state) const noexcept {
    xkb_state_unref(state);
}
void Keyboard::Free::operator()(xkb_compose_table *table) const noexcept {
    xkb_compose_table_unref(table);
}
void Keyboard::Free::operator()(xkb_compose_state *state) const noexcept {
    xkb_compose_state_unref(state);
}

Result<std::unique_ptr<Keyboard>> Keyboard::create(std::string_view keymap) {
    std::unique_ptr<Keyboard> result(new Keyboard);
    result->context_.reset(xkb_context_new(XKB_CONTEXT_NO_DEFAULT_INCLUDES));
    if (result->context_ != nullptr) {
        xkb_context_set_log_level(result->context_.get(), XKB_LOG_LEVEL_CRITICAL);
        result->keymap_.reset(xkb_keymap_new_from_buffer(result->context_.get(), keymap.data(),
                                                         keymap.size(), XKB_KEYMAP_FORMAT_TEXT_V1,
                                                         XKB_KEYMAP_COMPILE_NO_FLAGS));
    }
    if (result->keymap_ != nullptr) {
        result->state_.reset(xkb_state_new(result->keymap_.get()));
    }
    if (result->state_ == nullptr) {
        return failure("The compositor has sent a keyboard layout that cannot be read");
    }
    return result;
}

void Keyboard::set_modifiers(std::uint32_t held, std::uint32_t latched, std::uint32_t locked,
                             std::uint32_t layout) {
    xkb_state_update_mask(state_.get(), held, latched, locked, 0, 0, layout);
}

KeyboardState Keyboard::state() const {
    const auto active = [&](const char *name) {
        return xkb_state_mod_name_is_active(state_.get(), name, XKB_STATE_MODS_EFFECTIVE) > 0;
    };
    const auto layout = xkb_state_serialize_layout(state_.get(), XKB_STATE_LAYOUT_EFFECTIVE);
    const char *name = xkb_keymap_layout_get_name(keymap_.get(), layout);
    return {.caps_lock = active(XKB_MOD_NAME_CAPS),
            .num_lock = active(XKB_MOD_NAME_NUM),
            .layout = cut(name == nullptr ? "" : name, limits::name),
            .layouts = static_cast<int>(xkb_keymap_num_layouts(keymap_.get()))};
}

bool Keyboard::repeats(std::uint32_t key) const noexcept {
    return xkb_keymap_key_repeats(keymap_.get(), code_of(key)) != 0;
}

void Keyboard::load_compose() {
    if (std::exchange(compose_loaded_, true)) {
        return;
    }
    // What setlocale() would use, without setting up locales.
    const char *locale = "C";
    for (const char *name : {"LC_ALL", "LC_CTYPE", "LANG"}) {
        if (const char *value = std::getenv(name); value != nullptr && *value != '\0') {
            locale = value;
            break;
        }
    }
    const Handle<xkb_compose_table> table(
        xkb_compose_table_new_from_locale(context_.get(), locale, XKB_COMPOSE_COMPILE_NO_FLAGS));
    if (table != nullptr) {
        compose_.reset(xkb_compose_state_new(table.get(), XKB_COMPOSE_STATE_NO_FLAGS));
    }
}

void Keyboard::reset_compose() noexcept {
    if (compose_ != nullptr) {
        xkb_compose_state_reset(compose_.get());
    }
}

std::uint32_t Keyboard::shortcut(std::uint32_t code) const noexcept {
    const auto symbol_in = [&](xkb_layout_index_t layout) {
        const xkb_keysym_t *symbols = nullptr;
        const int count =
            xkb_keymap_key_get_syms_by_level(keymap_.get(), code, layout, 0, &symbols);
        return count == 1 ? symbols[0] : xkb_keysym_t{XKB_KEY_NoSymbol};
    };
    const auto current = symbol_in(xkb_state_key_get_layout(state_.get(), code));
    // Arrows and the like are the same everywhere.
    if (xkb_keysym_to_utf32(current) < 0x80 && current != XKB_KEY_NoSymbol) {
        return current;
    }
    const auto layouts = xkb_keymap_num_layouts_for_key(keymap_.get(), code);
    for (xkb_layout_index_t layout = 0; layout < layouts; ++layout) {
        if (const auto symbol = symbol_in(layout); latin(symbol)) {
            return symbol;
        }
    }
    return current;
}

std::string Keyboard::translate(KeyEvent &event, bool compose) {
    const auto code = code_of(event.key);
    auto *state = state_.get();
    const auto active = [&](const char *name) {
        return xkb_state_mod_name_is_active(state, name, XKB_STATE_MODS_EFFECTIVE) > 0;
    };
    event.modifiers = {.shift = active(XKB_MOD_NAME_SHIFT),
                       .control = active(XKB_MOD_NAME_CTRL),
                       .alt = active(XKB_MOD_NAME_ALT),
                       .super = active(XKB_MOD_NAME_LOGO),
                       .caps_lock = active(XKB_MOD_NAME_CAPS),
                       .num_lock = active(XKB_MOD_NAME_NUM)};
    event.symbol = xkb_state_key_get_one_sym(state, code);
    event.shortcut = shortcut(code);
    if (!event.pressed) {
        return {};
    }

    if (compose && !event.repeated) {
        load_compose();
    }
    if (compose && compose_ != nullptr) {
        auto *sequence = compose_.get();
        // Holding a key down does not type the sequence again.
        if (!event.repeated) {
            xkb_compose_state_feed(sequence, event.symbol);
        }
        switch (xkb_compose_state_get_status(sequence)) {
        case XKB_COMPOSE_COMPOSING:
            return {};
        case XKB_COMPOSE_CANCELLED:
            xkb_compose_state_reset(sequence);
            return {};
        case XKB_COMPOSE_COMPOSED: {
            const int length = xkb_compose_state_get_utf8(sequence, nullptr, 0);
            std::string text(static_cast<std::size_t>(length) + 1, '\0');
            xkb_compose_state_get_utf8(sequence, text.data(), text.size());
            text.pop_back();
            event.symbol = xkb_compose_state_get_one_sym(sequence);
            xkb_compose_state_reset(sequence);
            return text;
        }
        case XKB_COMPOSE_NOTHING:
            break;
        }
    }

    // Shortcuts are not text, unless the layout uses the modifier to reach the
    // character.
    for (const char *name : {XKB_MOD_NAME_CTRL, XKB_MOD_NAME_ALT, XKB_MOD_NAME_LOGO}) {
        const auto index = xkb_keymap_mod_get_index(keymap_.get(), name);
        if (active(name) && xkb_state_mod_index_is_consumed(state, code, index) <= 0) {
            return {};
        }
    }
    std::array<char, 64> text{};
    const int length = xkb_state_key_get_utf8(state, code, text.data(), text.size());
    const auto first = static_cast<unsigned char>(text[0]);
    if (length <= 0 || static_cast<std::size_t>(length) >= text.size() || first < 0x20 ||
        first == 0x7f) {
        return {};
    }
    return {text.data(), static_cast<std::size_t>(length)};
}

} // namespace minnow::wayland
