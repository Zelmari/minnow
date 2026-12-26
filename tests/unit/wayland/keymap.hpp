#pragma once

#include <cstdlib>
#include <string>
#include <xkbcommon/xkbcommon.h>

namespace minnow::wayland {

// What a compositor sends for a layout such as "us" or "us,ru".
inline std::string keymap(const char *layouts, const char *variants = "") {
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

} // namespace minnow::wayland
