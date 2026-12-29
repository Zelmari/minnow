#pragma once

#include "wayland/connection.hpp"

#include <cstdio>
#include <exception>
#include <wayland-client.h>

// The code generated for each protocol, and what turns it into C++. Only for
// source files: it brings in every protocol.
#include "cursor-shape-v1-client.h"
#include "ext-background-effect-v1-client.h"
#include "ext-data-control-v1-client.h"
#include "ext-idle-notify-v1-client.h"
#include "ext-image-capture-source-v1-client.h"
#include "ext-image-copy-capture-v1-client.h"
#include "ext-session-lock-v1-client.h"
#include "fractional-scale-v1-client.h"
#include "idle-inhibit-unstable-v1-client.h"
#include "single-pixel-buffer-v1-client.h"
#include "text-input-unstable-v3-client.h"
#include "viewporter-client.h"
#include "wlr-data-control-unstable-v1-client.h"
#include "wlr-output-power-management-unstable-v1-client.h"
#include "xdg-activation-v1-client.h"
#include "xdg-decoration-unstable-v1-client.h"
#include "xdg-output-unstable-v1-client.h"
#include "xdg-shell-client.h"
// A parameter in this one has a name that C++ reserves.
#ifdef __clang__
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wkeyword-macro"
#endif
#define namespace name_space
#include "wlr-layer-shell-unstable-v1-client.h"
#undef namespace
#ifdef __clang__
#pragma clang diagnostic pop
#endif

namespace minnow::wayland {

// Lets a function handle a protocol event, without the arguments that say
// which object it came from:
//     void configure(LayerWindow &window, std::uint32_t serial, ...);
//     listener{.configure = Callback<configure>::call}
// Nothing can be thrown through libwayland, so an exception ends here.
template <auto function> struct Callback;
template <typename T, typename... Args, void (*function)(T &, Args...)> struct Callback<function> {
    template <typename Proxy> static void call(void *data, Proxy *, Args... args) noexcept {
        try {
            function(*static_cast<T *>(data), args...);
        } catch (const std::exception &error) {
            std::fprintf(stderr, "minnow: a Wayland event failed: %s\n", error.what());
        }
    }
};

template <typename... Args> void ignore(void *, Args...) noexcept {}

template <typename T> struct ProtocolOf;
#define MINNOW_PROTOCOL(type, name)                                                                \
    template <> struct ProtocolOf<type> {                                                          \
        static constexpr Protocol value = Protocol::name;                                          \
    }
MINNOW_PROTOCOL(xdg_activation_v1, activation);
MINNOW_PROTOCOL(ext_background_effect_manager_v1, background_effect);
MINNOW_PROTOCOL(ext_data_control_manager_v1, clipboard);
MINNOW_PROTOCOL(wp_cursor_shape_manager_v1, cursor_shape);
MINNOW_PROTOCOL(zxdg_decoration_manager_v1, decoration);
MINNOW_PROTOCOL(wp_fractional_scale_manager_v1, fractional_scale);
MINNOW_PROTOCOL(zwp_idle_inhibit_manager_v1, idle_inhibit);
MINNOW_PROTOCOL(ext_idle_notifier_v1, idle_notify);
MINNOW_PROTOCOL(ext_image_copy_capture_manager_v1, image_capture);
MINNOW_PROTOCOL(zwlr_layer_shell_v1, layer_shell);
MINNOW_PROTOCOL(zwlr_output_power_manager_v1, output_power);
MINNOW_PROTOCOL(ext_session_lock_manager_v1, session_lock);
MINNOW_PROTOCOL(wp_single_pixel_buffer_manager_v1, single_pixel);
MINNOW_PROTOCOL(zwp_text_input_manager_v3, text_input);
MINNOW_PROTOCOL(wp_viewporter, viewporter);
MINNOW_PROTOCOL(ext_foreign_toplevel_image_capture_source_manager_v1, window_source);
MINNOW_PROTOCOL(zxdg_output_manager_v1, xdg_output);
MINNOW_PROTOCOL(xdg_wm_base, xdg_shell);
#undef MINNOW_PROTOCOL

} // namespace minnow::wayland
