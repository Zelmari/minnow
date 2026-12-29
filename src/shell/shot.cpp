#include "shell/shot.hpp"

#include "base/files.hpp"
#include "base/limits.hpp"
#include "base/picture.hpp"
#include "script/samples.hpp"
#include "script/types.hpp"
#include "shell/config_scene.hpp"
#include "shell/overlap.hpp"
#include "shell/placement.hpp"

#include <algorithm>
#include <array>
#include <cerrno>
#include <cmath>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <utility>
#include <zlib.h>

namespace minnow::shell {
namespace {

using namespace std::chrono_literals;
using wayland::Area;
using wayland::Size;

// Behind everything, so that windows without a background can be seen as well.
constexpr std::uint32_t backdrop = 0xff5a6374;
constexpr std::uint32_t dark = 0xff50586a;

// About as many bytes as it takes in the file of the settings.
std::size_t size_of(const Data &data) {
    std::size_t size = 4;
    if (const auto *text = std::get_if<std::string>(&data.value)) {
        size += text->size();
    } else if (const auto *list = std::get_if<Data::List>(&data.value)) {
        for (const auto &entry : *list) {
            size += size_of(entry);
        }
    } else if (const auto *table = std::get_if<Data::Table>(&data.value)) {
        for (const auto &[name, entry] : *table) {
            size += name.size() + size_of(entry);
        }
    }
    return size;
}

// minnow.settings without a file, so that a click on a switch shows what it does.
class Remembered final : public api::Settings {
  public:
    std::vector<std::string> names() override {
        std::vector<std::string> names;
        for (const auto &[name, value] : values_) {
            names.push_back(name);
        }
        return names;
    }
    std::optional<Data> get(std::string_view name, const std::optional<Data> &fallback) override {
        read(field(name));
        const auto found = values_.find(name);
        return found == values_.end() ? fallback : found->second;
    }
    Result<void> set(std::string_view name, const Data &value) override {
        const auto found = values_.find(name);
        const bool known = found != values_.end();
        if (known && found->second == value) {
            return {};
        }
        const auto size = size_ + name.size() + size_of(value) -
                          (known ? name.size() + size_of(found->second) : 0);
        if (size > limits::settings) {
            return failure(
                "Could not save \"" + std::string(name) + "\": there are too many settings", EFBIG);
        }
        size_ = size;
        values_.insert_or_assign(std::string(name), value);
        if (!known) {
            changed(names_field);
        }
        changed(field(name));
        return {};
    }
    Result<void> remove(std::string_view name) override {
        if (const auto found = values_.find(name); found != values_.end()) {
            size_ -= name.size() + size_of(found->second);
            values_.erase(found);
            changed(names_field);
            changed(field(name));
        }
        return {};
    }

  protected:
    void start() override {}
    void stop() noexcept override {}

  private:
    // One for each name, so that a change only reaches those who read this value.
    static Source::Field field(std::string_view name) noexcept {
        constexpr Source::Field above_members = 0x40000000;
        return above_members |
               static_cast<Source::Field>(std::hash<std::string_view>{}(name) % above_members);
    }

    std::map<std::string, Data, std::less<>> values_;
    std::size_t size_ = 0;
};

// The keys for "--key", with the names that on_key has.
std::optional<ui::KeyInput> find_key(std::string_view name) {
    using ui::Key;
    constexpr std::array<std::pair<std::string_view, Key>, 14> keys{{
        {"enter", Key::enter},
        {"escape", Key::escape},
        {"tab", Key::tab},
        {"space", Key::space},
        {"backspace", Key::backspace},
        {"delete", Key::remove},
        {"up", Key::up},
        {"down", Key::down},
        {"left", Key::left},
        {"right", Key::right},
        {"home", Key::home},
        {"end", Key::end},
        {"page_up", Key::page_up},
        {"page_down", Key::page_down},
    }};
    for (const auto &[known, key] : keys) {
        if (known == name) {
            return ui::KeyInput{.key = key, .text = key == Key::space ? " " : "", .modifiers = {}};
        }
    }
    return std::nullopt;
}

// The windows of a config on a monitor that does not exist.
class Studio final : public script::WindowHost {
  public:
    Studio(Loop &loop, text::Engine &text, const ShotOptions &options)
        : loop_(loop), options_(options),
          toolkit_(loop, text, options.images,
                   [this](const std::string &message) {
                       shot_.problems.push_back(
                           {.severity = script::Problem::Severity::warning, .message = message});
                   }),
          modules_(loop) {
        modules_.provide_simulated(script::Settings_type,
                                   [] { return std::make_unique<Remembered>(); });
        toolkit_.pictures.cache().set_icon_theme(icon_theme());
        toolkit_.pictures.set_folder(options.config.folder);
        monitor_.name = "DP-1";
        monitor_.size = options.monitor;
        monitor_.scale = options.scale;
    }
    ~Studio() override {
        drop([](const auto &) { return true; });
        engine_.reset();
        Reactor::run_effects();
    }
    Studio(const Studio &) = delete;
    Studio &operator=(const Studio &) = delete;

    Result<Shot> take() {
        auto engine = script::Engine::create({
            .folder = options_.config.folder,
            .modules = &modules_,
            .elements = &toolkit_.elements,
            .windows = this,
            .simulate = true,
            .problem = [this](const auto &problem) { shot_.problems.push_back(problem); },
            .log = [this](auto, std::string_view text) { print(text); },
        });
        if (!engine) {
            return std::unexpected(std::move(engine.error()));
        }
        engine_ = std::move(*engine);
        if (!options_.samples.empty()) {
            const auto samples = read_file(options_.samples);
            if (!samples) {
                return std::unexpected(samples.error());
            }
            if (!script::use_samples(*engine_, *samples, options_.samples)) {
                return std::move(shot_);
            }
        }
        if (!engine_->run_file(options_.config.name)) {
            return std::move(shot_); // the problems say why there is no picture
        }
        Reactor::run_effects();
        if (auto drawn = options_.window.empty() ? draw_monitor() : draw_window(); !drawn) {
            return std::unexpected(std::move(drawn.error()));
        }
        for (const auto &drawn : drawn_) {
            if (const auto found = find_overlap(drawn->scene->tree().root())) {
                shot_.problems.push_back(
                    {.severity = script::Problem::Severity::warning,
                     .message = "in the window '" + drawn->window->id() + "', " + *found +
                                " are on top of each other. A row or column around one of them "
                                "is smaller than its content, which 'shrink = 0' prevents"});
            }
        }
        return std::move(shot_);
    }

    void added(script::Window &window) override { windows_.push_back(&window); }
    void changed(script::Window & /*window*/) override {}
    void removed(script::Window &window) noexcept override {
        std::erase(windows_, &window);
        drop([&](const auto &drawn) { return drawn->window == &window; });
    }

  private:
    void print(std::string_view text) {
        constexpr std::size_t longest = 100'000;
        if (shot_.output.size() < longest) {
            shot_.output.append(text) += '\n';
        }
    }
    struct Drawn {
        script::Window *window;
        std::unique_ptr<ConfigScene> scene;
        bool by_user; // opened by a click or a key
        Area place{}; // on the monitor, in logical pixels, without its shadow
        // Room for the shadow.
        wayland::Margins around() const {
            return std::visit(
                [&](const auto &options) {
                    if constexpr (requires { options.shadow_room; }) {
                        return shadow_room(options.shadow_room, scene->tree());
                    } else {
                        return wayland::Margins{};
                    }
                },
                window->options());
        }
        // Everything that is drawn.
        Area whole() const {
            const auto [top, right, bottom, left] = around();
            return {place.x - left, place.y - top, place.width + left + right,
                    place.height + top + bottom};
        }
    };

    // What a window shows can have made other windows. They go with it, and removed()
    // hears of them in the middle of this.
    void drop(const auto &which) {
        const auto [from, to] = std::ranges::stable_partition(drawn_, std::not_fn(which));
        std::vector<std::unique_ptr<Drawn>> gone(std::make_move_iterator(from),
                                                 std::make_move_iterator(to));
        drawn_.erase(from, to);
        while (!gone.empty()) {
            gone.pop_back(); // the one that was made last goes first
        }
    }
    Drawn &make(script::Window &window) {
        auto drawn = std::make_unique<Drawn>(&window, nullptr, by_user_);
        drawn->scene = std::make_unique<ConfigScene>(toolkit_, *engine_, window, monitor_);
        Reactor::run_effects();
        drawn->scene->tree().set_gpu(false); // the picture is the same everywhere
        drawn->scene->tree().resize(0, 0, static_cast<float>(options_.scale));
        drawn_.push_back(std::move(drawn));
        return *drawn_.back();
    }
    static Measure measure(Drawn &drawn) {
        return [&drawn](Size room) { return content_size(*drawn.scene, room); };
    }
    // Elements ask for pictures when they are drawn, and those come from another
    // process. They may also have another size than expected.
    void draw_until_complete(const std::function<void()> &draw) {
        const auto deadline = Loop::Clock::now() + 5s;
        draw();
        while (toolkit_.pictures.loading() && Loop::Clock::now() < deadline) {
            while (toolkit_.pictures.loading() && Loop::Clock::now() < deadline) {
                loop_.turn(100ms);
            }
            draw();
        }
    }

    Result<void> draw_window() {
        const auto found = std::ranges::find(windows_, options_.window, &script::Window::id);
        if (found == windows_.end()) {
            std::string names;
            for (auto *window : windows_) {
                names += (names.empty() ? "" : ", ") + window->id();
            }
            return failure("There is no window '" + options_.window +
                           "'. The config has: " + (names.empty() ? "none" : names));
        }
        by_user_ = true; // nobody has opened it, so this shows what it can do
        auto &drawn = make(**found);
        const auto lay_out_again = [&] {
            const auto size = lay_out(drawn);
            drawn.place = {0, 0, size.width, size.height};
            update(drawn);
        };
        lay_out_again();
        if (auto done = act(lay_out_again); !done) {
            return done;
        }
        draw_until_complete([&] {
            const auto size = lay_out(drawn);
            const auto room = drawn.around();
            drawn.place = {room.left, room.top, size.width, size.height};
            const auto whole = drawn.whole();
            start_picture({whole.width, whole.height});
            draw(drawn);
        });
        return {};
    }
    // Its size, by itself.
    Size lay_out(Drawn &drawn) const {
        const auto room = options_.monitor;
        const auto fill = [&](Size size) {
            return Size{size.width > 0 ? size.width : room.width,
                        size.height > 0 ? size.height : room.height};
        };
        const auto measured = measure(drawn);
        const auto &options = drawn.window->options();
        if (const auto *bar = std::get_if<api::BarOptions>(&options)) {
            return fill(place(*bar, room, measured).size);
        }
        if (const auto *panel = std::get_if<api::PanelOptions>(&options)) {
            return fill(place(*panel, room, measured).size);
        }
        if (const auto *popup = std::get_if<api::PopupOptions>(&options)) {
            return place(*popup, {}, Side::bottom, room, measured).size;
        }
        if (const auto *window = std::get_if<api::WindowOptions>(&options)) {
            return window_size(*window, room, measured);
        }
        return room; // the lock screen
    }

    // Makes what is open, and puts everything where it belongs.
    void show_open() {
        drop([](const auto &drawn) { return !drawn->window->is_open(); });
        for (const bool popups : {false, true}) {
            // Content can open more windows.
            for (std::size_t i = 0; i < windows_.size(); ++i) {
                auto *window = windows_[i];
                const bool shown = std::ranges::any_of(
                    drawn_, [&](const auto &drawn) { return drawn->window == window; });
                if (!shown && window->is_open() &&
                    popups == (window->kind() == script::WindowKind::popup)) {
                    make(*window);
                }
            }
            arrange();
        }
    }
    Result<void> draw_monitor() {
        show_open();
        if (auto done = act([this] { show_open(); }); !done) {
            return done;
        }
        for (auto *window : windows_) {
            if (!window->is_open()) {
                shot_.closed.push_back(window->id());
            }
        }
        draw_until_complete([this] {
            arrange();
            draw_all();
        });
        return {};
    }

    // Does what a user would do. after: runs when something may have changed.
    Result<void> act(const std::function<void()> &after) {
        for (const auto &[kind, value] : options_.actions) {
            if (auto done = act(kind, value); !done) {
                return done;
            }
            Reactor::run_effects();
            by_user_ = kind != ShotOptions::Action::Kind::hover;
            after();
        }
        return {};
    }
    Result<void> act(ShotOptions::Action::Kind kind, const std::string &value) {
        using enum ShotOptions::Action::Kind;
        switch (kind) {
        case click:
            return point_at(value, ui::Button::left);
        case right_click:
            return point_at(value, ui::Button::right);
        case hover:
            return point_at(value, std::nullopt);
        case type:
            return type_text(value);
        case key:
            return press(value);
        }
        return {};
    }
    // Without a button, the pointer only goes there.
    Result<void> point_at(const std::string &id, std::optional<ui::Button> button) {
        auto *node = engine_->elements()->find(id);
        // "notes:website" is a part of the text of "notes".
        std::string_view part;
        if (const auto colon = id.find(':'); !node && colon != std::string::npos) {
            node = engine_->elements()->find(id.substr(0, colon));
            part = std::string_view(id).substr(colon + 1);
        }
        if (!node || !node->tree()) {
            return failure("There is no element with the id '" + id +
                           "' in the windows that are open");
        }
        auto &tree = *node->tree();
        const auto box = node->box();
        const auto now = Loop::Clock::now() + 1h; // see update()
        paint::Point place{box.x + box.width / 2, box.y + box.height / 2};
        if (!part.empty()) {
            const auto found = find_part(*node, part);
            if (!found) {
                return failure(
                    "The text of '" + id.substr(0, id.find(':')) +
                    "' shows no part with a style, link or handler of its own that is '" +
                    std::string(part) + "'");
            }
            place = *found;
        }
        tree.pointer_move(place, now);
        for (const bool pressed : {true, false}) {
            if (button) {
                tree.pointer_button(*button, pressed, {}, now);
            }
        }
        return {};
    }
    // The part with these letters or this link.
    static std::optional<paint::Point> find_part(ui::Node &node, std::string_view wanted) {
        const auto &text = node.get(ui::Prop::text);
        for (std::size_t i = 0; i < text.parts().size(); ++i) {
            const auto &part = text.parts()[i];
            if (part.link == wanted ||
                text.text().substr(part.begin, part.end - part.begin) == wanted) {
                if (const auto place = node.tree()->find_part(node, i)) {
                    return place;
                }
            }
        }
        return std::nullopt;
    }
    Result<void> type_text(const std::string &text) {
        for (auto drawn = drawn_.rbegin(); drawn != drawn_.rend(); ++drawn) {
            auto &tree = (*drawn)->scene->tree();
            const auto *entry = tree.focused();
            if (entry && entry->type() == ui::Type::entry && gets_keys(**drawn)) {
                tree.commit(text);
                return {};
            }
        }
        return failure("There is no entry with the focus to type into. Click on one first, or "
                       "give it autofocus = true. " +
                       std::string(keyboard_option));
    }
    static constexpr std::string_view keyboard_option =
        "A bar or panel needs keyboard = \"always\" or \"on_click\", and a popup that no click "
        "or key has opened needs \"always\"";
    // As on compositors other than Sway, where a popup without an entry gets none.
    static bool gets_keys(const Drawn &drawn) {
        return std::visit(
            [&]<typename T>(const T &options) {
                if constexpr (std::same_as<T, api::PopupOptions>) {
                    using enum api::PopupKeyboard;
                    return options.keyboard == always ||
                           (options.keyboard != none && drawn.by_user);
                } else if constexpr (requires { options.keyboard; }) {
                    return options.keyboard != api::KeyboardMode::none;
                } else {
                    return true;
                }
            },
            drawn.window->options());
    }
    // The key goes to the element with the focus, or else to the window that opened last.
    Result<void> press(const std::string &name) {
        const auto key = find_key(name);
        if (!key) {
            return failure("There is no key '" + name +
                           "'. Use enter, escape, tab, space, backspace, delete, up, down, left, "
                           "right, home, end, page_up or page_down, and --type for letters");
        }
        const auto focused =
            std::ranges::find_if(drawn_.rbegin(), drawn_.rend(), [](const auto &drawn) {
                return drawn->scene->tree().focused() && gets_keys(*drawn);
            });
        const auto last =
            std::ranges::find_if(drawn_.rbegin(), drawn_.rend(), [](const auto &drawn) {
                return drawn->window->kind() != script::WindowKind::bar && gets_keys(*drawn);
            });
        const auto target = focused != drawn_.rend() ? focused : last;
        if (target == drawn_.rend()) {
            return failure("There is no window that could get the key '" + name + "'. " +
                           std::string(keyboard_option));
        }
        auto &tree = (*target)->scene->tree();
        const auto now = Loop::Clock::now() + 1h; // see update()
        if (!tree.key_press(*key, now) && key->key == ui::Key::escape) {
            escape(*(*target)->window);
            return {};
        }
        tree.key_release(*key, now);
        return {};
    }
    static void escape(script::Window &window) {
        const auto *panel = std::get_if<api::PanelOptions>(&window.options());
        if (window.kind() == script::WindowKind::popup || (panel && panel->close_on_escape)) {
            window.dismiss();
        }
    }
    void draw_all() {
        start_picture(options_.monitor);
        using script::WindowKind;
        using wayland::Layer;
        for (const auto layer : {Layer::background, Layer::bottom}) {
            draw_layer(layer);
        }
        draw_kind(WindowKind::window);
        for (const auto layer : {Layer::top, Layer::overlay}) {
            draw_layer(layer);
        }
        draw_kind(WindowKind::popup);
        draw_kind(WindowKind::lock_screen);
    }
    void draw_kind(script::WindowKind kind) {
        for (const auto &drawn : drawn_) {
            if (drawn->window->kind() == kind) {
                draw(*drawn);
            }
        }
    }

    static std::optional<wayland::Layer> layer_of(const script::Window &window) {
        return std::visit(
            [](const auto &options) -> std::optional<wayland::Layer> {
                if constexpr (requires { options.layer; }) {
                    return place(options, {1, 1}, [](Size) { return Size{1, 1}; }).layer;
                } else {
                    return std::nullopt;
                }
            },
            window.options());
    }
    void draw_layer(wayland::Layer layer) {
        for (const auto &drawn : drawn_) {
            if (layer_of(*drawn->window) == layer) {
                draw(*drawn);
            }
        }
    }

    // What a compositor does: windows that reserve room come first, and the
    // others share what is left.
    void arrange() {
        const Area whole{0, 0, options_.monitor.width, options_.monitor.height};
        Area free = whole;
        for (const bool reserving : {true, false}) {
            for (const auto &drawn : drawn_) {
                std::optional<wayland::LayerWindow::Options> options;
                if (const auto *bar = std::get_if<api::BarOptions>(&drawn->window->options())) {
                    options = place(*bar, options_.monitor, measure(*drawn));
                } else if (const auto *panel =
                               std::get_if<api::PanelOptions>(&drawn->window->options())) {
                    options = place(*panel, options_.monitor, measure(*drawn));
                }
                if (options && (options->reserve > 0) == reserving) {
                    drawn->place = settle(*options, options->reserve < 0 ? whole : free);
                    update(*drawn);
                    if (reserving) {
                        shrink(free, *options);
                    }
                }
            }
        }
        for (const auto &drawn : drawn_) {
            const auto &options = drawn->window->options();
            if (const auto *window = std::get_if<api::WindowOptions>(&options)) {
                const auto size = window_size(*window, options_.monitor, measure(*drawn));
                drawn->place = {free.x + (free.width - size.width) / 2,
                                free.y + (free.height - size.height) / 2, size.width, size.height};
                update(*drawn);
            } else if (const auto *popup = std::get_if<api::PopupOptions>(&options)) {
                arrange(*drawn, *popup);
            } else if (std::holds_alternative<api::LockScreenOptions>(options)) {
                drawn->place = whole;
                update(*drawn);
            }
        }
    }
    static Area settle(const wayland::LayerWindow::Options &options, const Area &room) {
        const auto &[top, bottom, left, right] = options.anchors;
        const auto &margins = options.margins;
        const auto along = [](int start, int length, int size, bool near, bool far, int before,
                              int after) {
            if (size == 0) {
                return std::pair{start + before, std::max(length - before - after, 1)};
            }
            const int place = near == far ? start + (length - size) / 2
                              : near      ? start + before
                                          : start + length - size - after;
            return std::pair{place, size};
        };
        const auto [x, width] =
            along(room.x, room.width, options.size.width, left, right, margins.left, margins.right);
        const auto [y, height] = along(room.y, room.height, options.size.height, top, bottom,
                                       margins.top, margins.bottom);
        return {x, y, width, height};
    }
    static void shrink(Area &free, const wayland::LayerWindow::Options &options) {
        const auto &[top, bottom, left, right] = options.anchors;
        const auto &margins = options.margins;
        if (left && right && top != bottom) {
            const int size = options.reserve + (top ? margins.top : margins.bottom);
            free.y += top ? size : 0;
            free.height -= size;
        } else if (top && bottom && left != right) {
            const int size = options.reserve + (left ? margins.left : margins.right);
            free.x += left ? size : 0;
            free.width -= size;
        }
    }
    void arrange(Drawn &drawn, const api::PopupOptions &popup) {
        const auto *element = drawn.window->anchor();
        const auto parent = std::ranges::find_if(drawn_, [&](const auto &other) {
            return element && &other->scene->tree() == element->tree();
        });
        if (parent == drawn_.end()) {
            const auto message = "the popup '" + drawn.window->id() +
                                 "' is not in the picture, because no element with the id '" +
                                 popup.attach_to + "' is";
            if (!std::ranges::contains(shot_.problems, message, &script::Problem::message)) {
                shot_.problems.push_back(
                    {.severity = script::Problem::Severity::warning, .message = message});
            }
            return;
        }
        const auto *bar = std::get_if<api::BarOptions>(&(*parent)->window->options());
        const auto direction = bar ? inward(bar->position) : Side::bottom;
        const auto options =
            place(popup, element->box(), direction, options_.monitor, measure(drawn));
        const auto &at = options.anchor;
        const auto [width, height] = options.size;
        using To = wayland::Popup::Side;
        int x = at.x + (at.width - width) / 2;
        int y = at.y + (at.height - height) / 2;
        if (options.extend == To::top || options.extend == To::bottom) {
            y = options.extend == To::top ? at.y - height : at.y + at.height;
        } else {
            x = options.extend == To::left ? at.x - width : at.x + at.width;
        }
        const auto origin = (*parent)->whole();
        const auto fit = [](int start, int size, int room) {
            return std::max(std::min(start, room - size), 0);
        };
        drawn.place = {fit(origin.x + x + options.offset_x, width, options_.monitor.width),
                       fit(origin.y + y + options.offset_y, height, options_.monitor.height), width,
                       height};
        update(drawn);
    }

    int pixels(int length) const {
        return std::max(static_cast<int>(std::lround(length * options_.scale)), 1);
    }
    void update(Drawn &drawn) const {
        auto &tree = drawn.scene->tree();
        const auto room = drawn.around();
        const auto whole = drawn.whole();
        const auto edge = [this](int length) {
            return static_cast<float>(std::lround(length * options_.scale));
        };
        tree.resize(pixels(whole.width), pixels(whole.height), static_cast<float>(options_.scale),
                    {edge(room.top), edge(room.right), edge(room.bottom), edge(room.left)});
        tree.show();
        // Far enough in the future for every animation to end, and often enough
        // for rows of lists, which are made while drawing.
        const auto later = Loop::Clock::now() + 1h;
        for (int i = 0; i < 4; ++i) {
            tree.update(later + i * 1s);
            Reactor::run_effects();
        }
    }

    void start_picture(Size size) {
        shot_.width = pixels(size.width);
        shot_.height = pixels(size.height);
        shot_.pixels.resize(static_cast<std::size_t>(shot_.width) *
                            static_cast<std::size_t>(shot_.height));
        // Squares, as in image editors, show what can be seen through.
        const int side = pixels(16);
        std::uint32_t one = backdrop, other = dark;
        if (const auto &own = options_.background) {
            one = other = 0xff000000U | static_cast<std::uint32_t>(own->red) << 16U |
                          static_cast<std::uint32_t>(own->green) << 8U | own->blue;
        }
        for (int y = 0; y < shot_.height; ++y) {
            for (int x = 0; x < shot_.width; ++x) {
                pixel(x, y) = (x / side + y / side) % 2 == 0 ? one : other;
            }
        }
    }
    std::uint32_t &pixel(int x, int y) {
        return shot_.pixels[static_cast<std::size_t>(y) * static_cast<std::size_t>(shot_.width) +
                            static_cast<std::size_t>(x)];
    }

    void draw(Drawn &drawn) {
        update(drawn);
        auto &tree = drawn.scene->tree();
        const auto whole = drawn.whole();
        const int width = pixels(whole.width), height = pixels(whole.height);
        std::vector<std::uint32_t> content(static_cast<std::size_t>(width) *
                                           static_cast<std::size_t>(height));
        const std::array<paint::Area, 1> all{{{0, 0, width, height}}};
        raster_.begin({.data = content.data(), .width = width, .height = height, .stride = width},
                      all);
        tree.paint(raster_, all);
        raster_.end();
        const int left = static_cast<int>(std::lround(whole.x * options_.scale));
        const int top = static_cast<int>(std::lround(whole.y * options_.scale));
        for (int y = std::max(-top, 0); y < std::min(height, shot_.height - top); ++y) {
            for (int x = std::max(-left, 0); x < std::min(width, shot_.width - left); ++x) {
                const auto over =
                    content[static_cast<std::size_t>(y) * static_cast<std::size_t>(width) +
                            static_cast<std::size_t>(x)];
                auto &under = pixel(left + x, top + y);
                std::uint32_t mixed = 0;
                for (unsigned shift = 0; shift < 32; shift += 8) {
                    const auto back = (under >> shift & 0xffU) * (255 - (over >> 24U));
                    mixed |= std::min((over >> shift & 0xffU) + (back + 127) / 255, 255U) << shift;
                }
                under = mixed;
            }
        }
    }

    Loop &loop_;
    const ShotOptions &options_;
    Toolkit toolkit_;
    script::Modules modules_;
    wayland::Monitor monitor_;
    paint::Raster raster_;
    Shot shot_;
    std::unique_ptr<script::Engine> engine_;
    std::vector<script::Window *> windows_;
    std::vector<std::unique_ptr<Drawn>> drawn_;
    bool by_user_ = false; // what opens now does so because of a click or a key
};

// Stripes in the colors of a sunset, as the cover of an album or a copied picture.
std::shared_ptr<const Picture> sample_picture() {
    constexpr int width = 96, height = 96, stripe = 16;
    constexpr std::array<std::uint32_t, 6> colors{0xff2b2d5b, 0xff5a3d7a, 0xff9c4a7d,
                                                  0xffd9626b, 0xfff28f5c, 0xfff9c86b};
    std::vector<std::uint32_t> pixels;
    pixels.reserve(std::size_t{width} * height);
    for (std::size_t y = 0; y < height; ++y) {
        pixels.insert(pixels.end(), width, colors.at(y / stripe));
    }
    return Picture::create({.pixels = std::make_shared<const Pixels>(Pixels{
                                .width = width, .height = height, .data = std::move(pixels)})});
}

} // namespace

Result<Shot> take_shot(Loop &loop, const ShotOptions &options) {
    auto text = text::Engine::create();
    if (!text) {
        return std::unexpected(std::move(text.error()));
    }
    // Sample values name it "memory:1".
    const auto sample = sample_picture();
    const Reactor reactor(loop);
    return Studio(loop, **text, options).take();
}

std::string to_png(int width, int height, std::span<const std::uint32_t> pixels) {
    const auto number = [](std::string &text, std::uint32_t value) {
        for (const unsigned shift : {24U, 16U, 8U, 0U}) {
            text += static_cast<char>(value >> shift & 0xffU);
        }
    };
    std::string png = "\x89PNG\r\n\x1a\n";
    const auto chunk = [&](std::string_view type, std::string_view data) {
        number(png, static_cast<std::uint32_t>(data.size()));
        const auto start = png.size();
        png.append(type).append(data);
        const auto *bytes = reinterpret_cast<const Bytef *>(png.data() + start);
        number(png,
               static_cast<std::uint32_t>(crc32(0, bytes, static_cast<uInt>(png.size() - start))));
    };
    std::string header;
    number(header, static_cast<std::uint32_t>(width));
    number(header, static_cast<std::uint32_t>(height));
    header.append({8, 2, 0, 0, 0}); // red, green and blue with 8 bits each
    chunk("IHDR", header);

    std::string rows;
    rows.reserve(pixels.size() * 3 + static_cast<std::size_t>(height));
    for (std::size_t i = 0; i < pixels.size(); ++i) {
        if (i % static_cast<std::size_t>(width) == 0) {
            rows += '\0'; // each row begins with its filter, which is none
        }
        for (const unsigned shift : {16U, 8U, 0U}) {
            rows += static_cast<char>(pixels[i] >> shift & 0xffU);
        }
    }
    auto size = compressBound(rows.size());
    std::string packed(size, '\0');
    compress2(reinterpret_cast<Bytef *>(packed.data()), &size,
              reinterpret_cast<const Bytef *>(rows.data()), rows.size(), Z_DEFAULT_COMPRESSION);
    packed.resize(size);
    chunk("IDAT", packed);
    chunk("IEND", {});
    return png;
}

} // namespace minnow::shell
