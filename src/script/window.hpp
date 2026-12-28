#pragma once

#include "api/ui.hpp"
#include "base/reactive.hpp"
#include "script/element.hpp"
#include "script/types.hpp"

#include <array>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <variant>
#include <vector>

namespace minnow::script {

// What lock.lua may load, and what is wrong with one or with a lock screen elsewhere.
// minnow-lock and "minnow check" say the same.
inline constexpr std::array lock_screen_modules{&Minnow_type, &Ui_type, &Time_type,
                                                &LockScreen_type};
inline constexpr const char *lock_screen_missing =
    "it describes no lock screen. Use ui.lock_screen { ... }";
inline constexpr const char *lock_screen_only = "the lock screen shows only ui.lock_screen";
inline constexpr const char *lock_screen_twice =
    "there is already a lock screen. It covers every monitor";
inline constexpr const char *lock_screen_elsewhere =
    "the lock screen belongs into a file of its own, lock.lua. The program minnow-lock shows it";

// A window as a config describes it with ui.bar, ui.panel and so on.
// A WindowHost turns it into real ones, for example a bar into one on
// each monitor.
class Window final : public api::WindowHandle, public Owned {
  public:
    // In the order of WindowKind.
    using Options = std::variant<api::BarOptions, api::PanelOptions, api::PopupOptions,
                                 api::WindowOptions, api::MistakesOptions, api::LockScreenOptions>;

    // Takes the table with options at 1 of the stack.
    Window(Elements &elements, lua_State *state, WindowKind kind);
    ~Window() override;

    WindowKind kind() const noexcept { return static_cast<WindowKind>(options_.index()); }
    // The file and the line that describe it.
    std::pair<std::uint16_t, std::uint32_t> place() const noexcept { return {file_, line_}; }
    // What the options are right now, also those that are functions.
    const Options &options() const noexcept { return options_; }

    std::string id() override { return id_; }
    bool is_open() override;
    // They take effect a little later, at the end of the loop turn.
    Result<void> open() override;
    Result<void> close() override;
    Result<void> toggle() override;
    // The user wants to close it, with Escape for example. If the option 'open'
    // is a function, the config decides.
    void dismiss();

    // While checking a config: works out the options that are functions, although
    // it is closed.
    void try_options();

    // Popups: the element it belongs to, or null if there is none now.
    ui::Node *anchor() const;
    // The element whose handler opened it, or null if something else did.
    ui::Node *opener() const;
    // Whether `attach_to` is a function, so that it may name another element later.
    bool moves() const noexcept;
    // Puts the content into the root of a tree, and keeps it up to date for as
    // long as the result exists. push_monitor: pushes the argument of the
    // function for the content and returns 1.
    std::unique_ptr<Content> fill(ui::Node &root,
                                  std::function<int(lua_State *)> push_monitor = {}) const;

    // The defaults for its own options are different now.
    void defaults_changed() noexcept;
    // What this kind of window is like if it does not say, right now. elements: of
    // the config, or null for what Minnow does by itself.
    static Options defaults(Elements *elements, WindowKind kind);
    // Says what is wrong with the value on top of the stack for an option.
    static std::optional<Fault> check_option(Engine &engine, WindowKind kind,
                                             std::string_view option);

    // Reports a mistake in its options.
    void complain(std::string message, std::string word, std::string suggestion = {}) const;

  private:
    class Update;
    struct Dynamic {
        unsigned member;
        Reference function;
    };
    void retire() noexcept override;
    Origin origin(std::string_view role = {}) const;
    void read_options(lua_State *state, Options &into);
    void read_handlers(lua_State *state, int table);
    void check_names(lua_State *state, int table) const;
    void read(unsigned member, Options &into) const;
    void choose_id(lua_State *state, int table);
    void update();
    void notify(const Reference &handler, std::string_view name) const;
    Result<void> set_open(bool open);

    Elements &elements_;
    Options options_;
    std::string id_;
    Reference table_, content_, open_function_, on_open_, on_close_;
    std::vector<Dynamic> dynamic_;
    ui::Handle opened_at_; // the element whose handler did it
    std::uint32_t line_ = 0;
    std::uint16_t file_ = 0;
    bool open_ = false;
    bool shown_ = false; // what the host was told
    bool added_ = false;
    bool dismissed_ = false; // on_close has already run
    bool trying_ = false;    // in try_options()
    bool stale_ = false;     // the defaults have changed
    Scope scope_;
};

// Whether a kind of window has this option itself, unlike "background".
bool is_window_option(WindowKind kind, std::string_view name) noexcept;

// Implemented by the shell.
class WindowHost {
  public:
    virtual ~WindowHost() = default;
    // The config described a window, which is often still closed. Comes while
    // the config runs, so call fill() later.
    virtual void added(Window &window) = 0;
    // Other options, or it should open or close. Never comes inside of a handler
    // of an element.
    virtual void changed(Window &window) = 0;
    // Every Content of the window must be destroyed in here.
    virtual void removed(Window &window) noexcept = 0;
};

} // namespace minnow::script
