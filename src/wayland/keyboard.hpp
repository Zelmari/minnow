#pragma once

#include "base/error.hpp"
#include "wayland/input.hpp"

#include <cstdint>
#include <memory>
#include <string>
#include <string_view>

struct xkb_compose_state;
struct xkb_compose_table;
struct xkb_context;
struct xkb_keymap;
struct xkb_state;

namespace minnow::wayland {

// Turns keys into symbols and text with a keymap. Knows nothing about Wayland.
// It costs about 0.4 MiB, so it only exists while a window has the focus.
class Keyboard {
  public:
    static Result<std::unique_ptr<Keyboard>> create(std::string_view keymap);

    void set_modifiers(std::uint32_t held, std::uint32_t latched, std::uint32_t locked,
                       std::uint32_t layout);
    bool repeats(std::uint32_t key) const noexcept;

    // Fills in symbol, shortcut and modifiers from event.key, and returns the
    // text. With compose, dead keys and compose sequences work; the first use
    // reads the table for the user's language.
    std::string translate(KeyEvent &event, bool compose);
    KeyboardState state() const;
    // Forgets an unfinished sequence.
    void reset_compose() noexcept;

  private:
    struct Free {
        void operator()(xkb_context *context) const noexcept;
        void operator()(xkb_keymap *keymap) const noexcept;
        void operator()(xkb_state *state) const noexcept;
        void operator()(xkb_compose_table *table) const noexcept;
        void operator()(xkb_compose_state *state) const noexcept;
    };
    template <typename T> using Handle = std::unique_ptr<T, Free>;

    Keyboard() noexcept = default;
    void load_compose();
    std::uint32_t shortcut(std::uint32_t code) const noexcept;

    Handle<xkb_context> context_;
    Handle<xkb_keymap> keymap_;
    Handle<xkb_state> state_;
    Handle<xkb_compose_state> compose_;
    bool compose_loaded_ = false;
};

} // namespace minnow::wayland
