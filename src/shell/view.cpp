#include "shell/view.hpp"

#include "desktop/compositor.hpp"
#include "shell/convert.hpp"
#include "shell/tooltip.hpp"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <malloc.h>

namespace minnow::shell {
namespace {

using namespace std::chrono_literals;

// How long a click counts as the reason for a menu that opens.
constexpr auto action_lifetime = 1s;

// The rows of a window with round corners, in logical pixels. Rows that are
// equally wide are one area.
std::vector<wayland::Area> rounded(wayland::Size size, const paint::Corners &corners) {
    std::vector<wayland::Area> areas;
    const auto cut = [](float radius, int distance) {
        // How far the arc is from the side, at the middle of a row that far from the end.
        const auto rest = radius - static_cast<float>(distance) - 0.5F;
        return rest <= 0 ? 0
                         : static_cast<int>(std::ceil(
                               radius - std::sqrt(std::fmax(radius * radius - rest * rest, 0.F))));
    };
    for (int y = 0; y < size.height; ++y) {
        const int below = size.height - 1 - y;
        const int left = std::max(cut(corners.top_left, y), cut(corners.bottom_left, below));
        const int right = std::max(cut(corners.top_right, y), cut(corners.bottom_right, below));
        const wayland::Area row{left, y, std::max(size.width - left - right, 0), 1};
        if (!areas.empty() && areas.back().x == row.x && areas.back().width == row.width) {
            ++areas.back().height;
        } else {
            areas.push_back(row);
        }
    }
    return areas;
}

// Joins areas until none of them cuts through something that is blurred.
void widen(const ui::Tree &tree, wayland::Damage &damage) {
    for (bool again = true; again;) {
        again = false;
        ui::Damage wanted;
        for (const auto &area : damage.areas()) {
            wanted.add(to_paint(area));
        }
        tree.widen(wanted);
        for (const auto &area : wanted.areas()) {
            if (!damage.contains(to_wayland(area))) {
                damage.add(to_wayland(area));
                again = true;
            }
        }
    }
}

} // namespace

// --- Screen ---

Screen::Screen(Toolkit &toolkit, wayland::Connection &connection, gpu::Gpu::Options gpu)
    : toolkit_(toolkit), connection_(connection), gpu_options_(std::move(gpu)),
      quiet_(toolkit.loop, [this] { empty(); }), activation_(connection),
      hook_(toolkit.loop.on_prepare([this] {
          if (tooltip_ && tooltip_->empty()) {
              hide_tooltip(); // its function returns nothing any more
          }
          follow_click();
          retired_.clear();
      })) {}

Screen::~Screen() = default;

Graphics &Screen::use_graphics() {
    if (!graphics_) {
        graphics_ = std::make_unique<Graphics>(connection_, gpu_options_, [this] {
            for (const auto *view : views_) {
                view->window_->request_frame(); // with the fallback
            }
        });
    }
    return *graphics_;
}

void Screen::retry_gpu() {
    if (graphics_) {
        const bool failed = !graphics_->problem().empty();
        graphics_->start_over();
        for (auto *view : views_) {
            if (failed) {
                view->effects_.reset(); // it has given up until its window is hidden
            }
            view->window_->request_frame();
        }
    }
}

std::optional<wayland::UserAction> Screen::user_action() const {
    if (action_.seat == 0 || Loop::Clock::now() - action_time_ > action_lifetime) {
        return std::nullopt;
    }
    return action_;
}

// Sway takes a click in a popup of a bar for one on the workspace behind it. If
// the popup had the keyboard, no window has it after the popup has closed. And
// whenever a bar or panel changes, for example its size, Sway takes the keyboard
// from the one that has it, unless that always wants it. No protocol tells that,
// so this is the only place that asks for a compositor.
bool Screen::on_sway() {
    if (!on_sway_) {
        using desktop::Compositor;
        const auto addresses =
            Compositor::addresses([](const char *name) { return std::getenv(name); });
        on_sway_ = Compositor::of(connection_, addresses).kind == Compositor::Kind::sway;
    }
    return *on_sway_;
}

std::string Screen::likely_monitor() const {
    if (connection_.monitor(action_monitor_)) {
        return action_monitor_;
    }
    const auto monitors = connection_.monitors();
    return monitors.empty() ? std::string() : monitors.front()->name;
}

View *Screen::find(const ui::Tree *tree) const noexcept {
    const auto found = std::ranges::find_if(views_, [&](const View *view) {
        return tree && view->scene_ && &view->scene_->tree() == tree;
    });
    return found == views_.end() ? nullptr : *found;
}

void Screen::acted(const View &view, const wayland::UserAction &action) {
    action_ = action;
    action_time_ = Loop::Clock::now();
    activation_.acted(view.window(), action, action_time_);
    if (auto monitor = view.monitor(); !monitor.empty()) {
        action_monitor_ = std::move(monitor);
    }
}

void Screen::after_answers(std::function<void()> callback) {
    // Some compositors answer when they have handled everything else.
    connection_.after_sync([this, callback = std::move(callback)]() mutable {
        connection_.after_sync(std::move(callback));
    });
}

void Screen::pressed(View &view, const ui::Node *element) {
    after_answers([this, click = ++clicks_] { settled_clicks_ = click; });
    for (auto *other : std::vector(views_)) {
        other->clicked_ = view.belongs_to(*other);
        if (!other->clicked_) {
            other->clicked_outside(view, element);
        }
    }
}

void Screen::released() {
    after_answers([this, click = ++clicks_] { settled_clicks_ = click; });
    released_ = true;
    toolkit_.loop.defer([] {}); // the hook runs after the effects
}

void Screen::follow_click() {
    if (std::exchange(released_, false)) {
        for (auto *view : std::vector(views_)) {
            view->click_ended();
        }
    }
}

// Usually the user has clicked in another program. But a click in our own
// windows can take the keyboard away too, and the compositor may tell so before
// or after the click itself.
void Screen::keyboard_left(View &from) {
    from.left_keyboard_ = true;
    pointer_crossed_ = false;
    if (std::exchange(keyboard_leaving_, true)) {
        return;
    }
    after_answers([this, clicks = settled_clicks_] {
        keyboard_leaving_ = false;
        // Sway takes it from a window with keyboard = "always" for a click
        // elsewhere, and gives it back at once. If the focus follows the mouse,
        // it does so when the pointer enters a window too, and then tells about
        // the pointer afterwards.
        std::vector<const View *> returned;
        for (auto *view : std::vector(views_)) {
            if (!std::exchange(view->left_keyboard_, false)) {
                continue;
            }
            if (view->has_keyboard_ && !pointer_crossed_) {
                returned.push_back(view);
            }
            const auto has_keys = [&](const View *other) {
                return other->belongs_to(*view) && other->has_keyboard_;
            };
            const auto has_pointer = [&](const View *other) {
                return other->belongs_to(*view) && other->pointer_;
            };
            const bool entered = pointer_crossed_ && std::ranges::any_of(views_, has_pointer);
            if (std::ranges::none_of(views_, has_keys) || (view->has_keyboard_ && !entered)) {
                view->release_keyboard();
            }
        }
        const bool clicked = clicks != clicks_;
        const bool gone = std::ranges::none_of(views_, &View::has_keyboard_);
        for (auto *view : std::vector(views_)) {
            const auto belongs = [&](const View *other) { return other->belongs_to(*view); };
            // A click in the window itself may have brought another program to the front.
            const bool lost =
                clicked ? gone && view->clicked_ : gone || std::ranges::any_of(returned, belongs);
            if (view->had_keyboard_ && lost) {
                view->had_keyboard_ = view->has_keyboard_;
                view->keyboard_lost();
            }
        }
    });
}

bool Screen::open_clipboard() {
    if (!clipboard_) {
        auto created = wayland::Clipboard::create(connection_, [this] {
            // What there is becomes known a moment after the first use.
            if (!std::exchange(clipboard_known_, true) && pasting_) {
                read_clipboard();
            }
        });
        if (!created) {
            connection_.on_problem.emit(created.error());
            return false;
        }
        clipboard_ = std::move(*created);
    }
    return true;
}

void Screen::copy(std::string_view text) {
    if (open_clipboard()) {
        clipboard_->write_text(std::string(text));
    }
}

void Screen::paste(View &view) {
    if (!open_clipboard()) {
        return;
    }
    pasting_ = &view;
    if (clipboard_known_) {
        read_clipboard();
    }
}

void Screen::read_clipboard() {
    if (!clipboard_->has_text()) {
        pasting_ = nullptr;
        return;
    }
    // The clipboard wipes the text afterwards: the entry may be for a password.
    clipboard_->read_text([this](const Result<std::string> &text) {
        auto *view = std::exchange(pasting_, nullptr);
        if (view && text) {
            view->scene()->tree().paste(*text);
        }
    });
}

void Screen::show_tooltip(View &view, const ui::Node *node) {
    if (node && tooltip_ && &tooltip_->parent() == &view && tooltip_->window().visible() &&
        tooltip_->update(*node)) {
        return;
    }
    hide_tooltip();
    if (!node) {
        return;
    }
    tooltip_ = std::make_unique<Tooltip>(*this, view, *node);
    if (tooltip_->empty() || !tooltip_->show()) {
        hide_tooltip();
    }
}

void Screen::hide_tooltip() {
    if (tooltip_) {
        // Destroyed later, because this can come while its parent draws.
        tooltip_->hide();
        retire(std::exchange(tooltip_, nullptr));
    }
}

void Screen::retire(std::unique_ptr<View> view) {
    if (view) {
        retired_.push_back(std::move(view));
        toolkit_.loop.defer([] {}); // so that the hook runs again
    }
}

void Screen::empty() {
    toolkit_.text.shrink();
    raster_.shrink();
    malloc_trim(0);
}

// --- View ---

bool View::belongs_to(const View &other) const {
    const auto *view = this;
    while (view && view != &other) {
        view = view->parent_view();
    }
    return view != nullptr;
}

View::~View() {
    if (self_) {
        *self_ = nullptr;
    }
    left();
    if (scene_) {
        scene_->view_ = nullptr;
    }
}

wayland::Size View::room() const {
    const auto *monitor = screen_.connection_.monitor(this->monitor());
    if (!monitor) {
        monitor = screen_.connection_.monitor(screen_.likely_monitor());
    }
    return monitor ? monitor->size : wayland::Size{1920, 1080};
}

void View::set_scene(std::unique_ptr<Scene> scene) {
    const auto old = std::exchange(scene_, std::move(scene));
    if (old) {
        // Its tooltip has to go now, because it cannot say so any more.
        screen_.show_tooltip(*this, nullptr);
        old->view_ = nullptr;
    }
    scene_->view_ = this;
    if (window_->visible()) {
        replaced_ = true;
        text_field_ = {};
        composing_ = false;
        window_->set_text_field(std::nullopt);
        window_->set_cursor(wayland::Cursor::normal);
        if (screen_.pasting_ == this) {
            screen_.pasting_ = nullptr;
        }
        fit();
        begin();
    }
}

// The tree fills the window, apart from the room for its shadow.
void View::fit() {
    const auto [width, height] = window_->pixel_size();
    const auto [top, right, bottom, left] = window_->around();
    const auto pixels = [&](int length) {
        return static_cast<float>(std::lround(length * window_->scale()));
    };
    scene_->tree().resize(width, height, static_cast<float>(window_->scale()),
                          {pixels(top), pixels(right), pixels(bottom), pixels(left)});
}

wayland::Margins View::shadow_room(const std::optional<api::Edges> &given,
                                   const wayland::Margins &before) {
    auto room = shell::shadow_room(given, scene()->tree());
    if (!given && window().visible()) {
        // A shadow that fades out needs its room until the end.
        room = whole_pixels({.top = std::max(room.top, before.top),
                             .right = std::max(room.right, before.right),
                             .bottom = std::max(room.bottom, before.bottom),
                             .left = std::max(room.left, before.left)},
                            window().scale());
    }
    // Some compositors count from where the window was at the click until the
    // button or finger goes up, so it has to stay there.
    if (held_ > 0 && window().visible() && (room.top != before.top || room.left != before.left)) {
        room.top = before.top;
        room.left = before.left;
        room_waits_ = true;
    }
    return room;
}

void View::hold_place(int buttons) {
    held_ = std::max(held_ + buttons, 0);
    if (held_ == 0 && std::exchange(room_waits_, false)) {
        window_->request_frame();
    }
}

void View::begin() {
    auto &tree = scene_->tree();
    tree.show();
    if (has_keyboard_) {
        tree.keyboard_enter();
    }
    if (pointer_) {
        tree.pointer_move(*pointer_, Loop::Clock::now());
    }
    window_->request_frame();
}

Result<void> View::show() {
    if (window_->visible()) {
        scene_->tree().show(); // it may be fading out
        return {};
    }
    const auto *monitor = screen_.connection_.monitor(this->monitor());
    if (!monitor) {
        monitor = screen_.connection_.monitor(screen_.likely_monitor());
    }
    scene_->tree().resize(0, 0, static_cast<float>(monitor ? monitor->scale : 1));
    scene_->tree().set_gpu(screen_.gpu_works());
    arrange();
    if (auto shown = window_->show(); !shown) {
        return shown;
    }
    screen_.views_.push_back(this);
    replaced_ = false;
    begin();
    return {};
}

void View::close() {
    if (window_->visible()) {
        scene_->tree().close(); // calls faded_out()
    } else {
        gone(false);
    }
}

void View::faded_out() {
    hide();
    gone(false);
}

void View::hide() {
    window_->hide();
    left();
}

void View::closed() {
    left();
    gone(true);
}

// The window is hidden, whatever the reason.
void View::left() noexcept {
    if (std::erase(screen_.views_, this) == 0) {
        return;
    }
    if (screen_.pasting_ == this) {
        screen_.pasting_ = nullptr;
    }
    scene_->tree().hide();
    effects_.reset();
    pointer_.reset();
    text_field_ = {};
    shape_ = {};
    if (has_keyboard_) {
        screen_.keyboard_left(*this);
    }
    has_keyboard_ = had_keyboard_ = left_keyboard_ = clicked_ = composing_ = resized_ = holding_ =
        room_waits_ = false;
    held_ = 0;
    screen_.tidy_later();
}

void View::rearrange() {
    if (window_->visible() && arrange()) {
        hold();
    }
}

std::shared_ptr<View *> View::self() {
    if (!self_) {
        self_ = std::make_shared<View *>(this);
    }
    return self_;
}

// Drawing before the compositor has confirmed a new size would show the new
// content cut off or with a gap, for one frame. It answers at once, unless it
// does not allow another size. Then this goes on anyway.
void View::hold() {
    if (std::exchange(holding_, true)) {
        return;
    }
    screen_.after_answers([self = self()] {
        if (auto *view = *self; view && std::exchange(view->holding_, false)) {
            view->window_->request_frame();
        }
    });
}

void View::prepare(wayland::Changes &changes) {
    fit();
    const bool fresh = std::exchange(resized_, false);
    holding_ = holding_ && !fresh;
    if (holding_) {
        return;
    }
    scene_->tree().set_gpu(screen_.gpu_works());
    if (arrange() && !fresh) {
        hold();
        return;
    }
    fit();
    auto &tree = scene_->tree();
    // Nothing appears anew after a reload, so nothing should fade in.
    auto &elements = screen_.toolkit_.elements;
    const bool jump = std::exchange(replaced_, false) && !elements.reduced_motion();
    if (jump) {
        elements.set_reduced_motion(true);
    }
    const auto &damage = tree.update(Loop::Clock::now());
    if (jump) {
        elements.set_reduced_motion(false);
    }
    if (window_->visible() && switch_drawing()) {
        return;
    }
    for (const auto &area : damage.areas()) {
        changes.damage.add(to_wayland(area));
    }
    if (effects_) {
        widen(tree, changes.damage);
    }
    if (window_->visible()) {
        describe_areas();
    }
}

bool View::switch_drawing() {
    auto &tree = scene_->tree();
    if (tree.needs_gpu()) {
        screen_.use_graphics().use(tree.gpu_settings());
    }
    if (tree.needs_gpu() == (effects_ != nullptr)) {
        if (effects_) {
            effects_->tidy();
        }
        return false;
    }
    if (effects_) {
        effects_.reset();
        return true;
    }
    auto reasons = tree.gpu_reasons();
    effects_ = std::make_unique<WindowEffects>(
        *screen_.graphics_, screen_.toolkit_.elements, *window_,
        reasons.empty() ? gpu::Reason{} : std::move(reasons.front()),
        [this](std::string_view place, std::string message) {
            scene_->complain(place, std::move(message));
        });
    return true;
}

void View::paint(const wayland::Frame &frame) {
    std::vector<paint::Area> areas;
    areas.reserve(frame.repaint.areas().size());
    for (const auto &area : frame.repaint.areas()) {
        areas.push_back(to_paint(area));
    }
    if (effects_ && effects_->paint(scene_->tree(), areas)) {
        return;
    }
    auto &raster = screen_.raster_;
    raster.begin({.data = frame.pixels,
                  .width = frame.size.width,
                  .height = frame.size.height,
                  .stride = frame.stride},
                 areas);
    scene_->tree().paint(raster, areas);
    raster.end();
}

void View::describe_areas() {
    const auto &root = scene_->tree().root();
    const auto &background = root.get(ui::Prop::background);
    Shape shape{.size = window_->size(),
                .around = window_->around(),
                .corners = root.get(ui::Prop::radius).corners(),
                .opaque = background.kind() == ui::Value::Kind::color &&
                          background.color().alpha == 255 &&
                          root.get(ui::Prop::opacity).number() >= 1,
                .blur = wants_blur()};
    if (shape == shape_) {
        return;
    }
    shape_ = shape;
    const bool square = shape.corners == paint::Corners{};
    const auto &[top, right, bottom, left] = shape.around;
    const wayland::Size size{std::max(shape.size.width - left - right, 0),
                             std::max(shape.size.height - top - bottom, 0)};
    window_->set_opaque_area(shape.opaque && square
                                 ? std::vector{wayland::Area{left, top, size.width, size.height}}
                                 : std::vector<wayland::Area>{});
    auto blurred =
        shape.blur && !shape.opaque ? rounded(size, shape.corners) : std::vector<wayland::Area>{};
    for (auto &area : blurred) {
        area.x += left;
        area.y += top;
    }
    window_->set_blur_area(std::move(blurred));
}

void View::pointer(const wayland::PointerEvent &event) {
    using Kind = wayland::PointerEvent::Kind;
    auto &tree = scene_->tree();
    const auto now = Loop::Clock::now();
    const auto position = to_point(event.x, event.y);
    switch (event.kind) {
    case Kind::enter:
        screen_.pointer_crossed_ = true;
        hold_place(-held_);
        [[fallthrough]];
    case Kind::move:
        pointer_ = position;
        tree.pointer_move(position, now);
        break;
    case Kind::leave:
        screen_.pointer_crossed_ = true;
        hold_place(-held_);
        pointer_.reset();
        tree.pointer_leave();
        break;
    case Kind::press: {
        hold_place(1);
        screen_.acted(*this, event.action);
        screen_.pressed(*this, tree.hit(position));
        tree.pointer_button(to_button(event.button), true, modifiers_, now);
        break;
    }
    case Kind::release:
        hold_place(-1);
        screen_.acted(*this, event.action);
        tree.pointer_button(to_button(event.button), false, modifiers_, now);
        screen_.released();
        break;
    case Kind::scroll:
        tree.pointer_scroll(to_scroll(event), modifiers_, now);
        break;
    }
}

void View::touch(const wayland::TouchEvent &event) {
    using Kind = wayland::TouchEvent::Kind;
    auto &tree = scene_->tree();
    const auto now = Loop::Clock::now();
    const auto position = to_point(event.x, event.y);
    switch (event.kind) {
    case Kind::down: {
        hold_place(1);
        screen_.acted(*this, event.action);
        screen_.pressed(*this, tree.hit(position));
        tree.touch_down(event.id, position, now);
        break;
    }
    case Kind::move:
        tree.touch_move(event.id, position, now);
        break;
    case Kind::up:
        hold_place(-1);
        screen_.acted(*this, event.action);
        tree.touch_up(event.id, now);
        screen_.released();
        break;
    case Kind::cancel:
        hold_place(-held_);
        tree.touch_cancel();
        screen_.released();
        break;
    }
}

void View::keyboard_focus(bool focused) {
    has_keyboard_ = focused;
    auto &tree = scene_->tree();
    if (focused) {
        // Sway gives it to a window that opens, and may take it back at once.
        screen_.after_answers([self = self()] {
            if (auto *view = *self; view && view->has_keyboard_) {
                view->had_keyboard_ = true;
            }
        });
        tree.keyboard_enter();
    } else {
        modifiers_ = {};
        tree.keyboard_leave();
        screen_.keyboard_left(*this);
    }
}

void View::key(const wayland::KeyEvent &event) {
    modifiers_ = to_ui(event.modifiers);
    const auto input = to_key(event);
    auto &tree = scene_->tree();
    const auto now = Loop::Clock::now();
    if (!event.pressed) {
        tree.key_release(input, now);
        return;
    }
    screen_.acted(*this, event.action);
    if (!tree.key_press(input, now) && input.key == ui::Key::escape && !input.repeat) {
        escaped();
    }
}

void View::edit_text(const wayland::TextEdit &edit) {
    auto &tree = scene_->tree();
    if (std::exchange(composing_, !edit.preedit.empty())) {
        tree.compose({}, 0);
    }
    if (edit.delete_before != 0 || edit.delete_after != 0) {
        tree.delete_around(edit.delete_before, edit.delete_after);
    }
    if (!edit.insert.empty()) {
        tree.commit(edit.insert);
    }
    if (composing_) {
        tree.compose(edit.preedit, edit.preedit_end < 0
                                       ? edit.preedit.size()
                                       : static_cast<std::size_t>(edit.preedit_end));
    }
}

void View::show_cursor(ui::Cursor cursor) {
    window_->set_cursor(to_wayland(cursor));
}

void View::show_text_input(const ui::TextInput &input) {
    if (!input.active) {
        text_field_ = {};
        window_->set_text_field(std::nullopt);
        return;
    }
    const auto *focused = scene_->tree().focused();
    const auto field = focused ? focused->handle() : ui::Handle{};
    if (std::exchange(text_field_, field) != field) {
        window_->set_text_field(std::nullopt); // input methods start over
    }
    window_->set_text_field(to_field(input));
}

} // namespace minnow::shell
