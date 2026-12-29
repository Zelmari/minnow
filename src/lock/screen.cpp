#include "lock/screen.hpp"

#include <algorithm>
#include <utility>

namespace minnow::lock {
namespace {

using ui::Prop;
using ui::Value;

// Caches are only worth their memory while something changes.
constexpr auto quiet_time = std::chrono::seconds(10);
constexpr auto quiet_slack = std::chrono::seconds(5);

constexpr auto hidden_wait = std::chrono::seconds(3);
// A monitor that is off never shows a frame, but no desktop either.
constexpr auto hidden_limit = std::chrono::seconds(2);
constexpr auto focus_wait = std::chrono::milliseconds(500);

// Without fonts there is only color. Something must say that keys arrive.
std::uint32_t plain_color(const Status &status) noexcept {
    if (status.checking) {
        return 0xff18406a;
    }
    if (!status.problem.empty()) {
        return 0xff6a1c1c;
    }
    return status.typed % 2 == 0 ? 0xff101218 : 0xff242834;
}

void collect_entries(const ui::Node &node, std::vector<ui::Handle> &entries) {
    if (node.type() == ui::Type::entry) {
        entries.push_back(node.handle());
    }
    for (std::size_t i = 0; i < node.child_count(); ++i) {
        collect_entries(*node.child(i), entries);
    }
}

} // namespace

// What one monitor shows. Nothing the user does reaches the elements: keys go to
// the Unlocker, and the pointer is hidden.
class Screen::Monitor final : public wayland::WindowOwner, public ui::Host {
  public:
    Monitor(Screen &screen, const wayland::Monitor &monitor)
        : screen_(screen), name_(monitor.name), window_(*screen.lock_, monitor.name, *this),
          wake_(screen.loop_, [this] { tree_->wake(ui::Clock::now()); }),
          hidden_(screen.loop_, [this] {
              // The compositor does not want a new frame.
              if (!std::exchange(paused_, true)) {
                  view_->pause();
              }
          }) {
        window_.set_cursor(wayland::Cursor::none);
        fill(monitor);
    }

    const std::string &name() const noexcept { return name_; }
    Result<void> show() { return window_.show(); }
    void hide() { window_.hide(); }
    bool focused() const noexcept { return focused_; }
    // Whether the compositor has shown a frame of it.
    bool shown() const noexcept { return shown_; }

    void fill(const wayland::Monitor &monitor) {
        if (screen_.look_ != nullptr) {
            tree_ = std::make_unique<ui::Tree>(screen_.toolkit_->elements, *this);
            tree_->set_gpu(false); // a driver must never be what keeps somebody out
            view_ = screen_.look_->show(tree_->root(), monitor);
            view_->update(screen_.unlocker_.status());
            tree_->show();
            if (focused_) {
                tree_->keyboard_enter();
            }
        }
        paused_ = false;
        request_frame();
    }
    // The elements must go before the look.
    void empty() {
        view_.reset();
        entries_.clear();
        wake_.stop();
        hidden_.stop();
        tree_.reset();
    }
    void update(const Status &status) {
        if (view_ != nullptr) {
            view_->update(status);
        }
        // Also for the dots, which are not part of the look.
        request_frame();
    }

  private:
    struct Entry {
        ui::Handle handle;
        std::size_t dots;
    };

    // Every entry shows a dot for each character, and never has the password.
    void show_dots() {
        std::vector<ui::Handle> found;
        collect_entries(tree_->root(), found);
        const std::size_t typed = screen_.unlocker_.status().typed;
        std::vector<Entry> entries;
        for (const auto handle : found) {
            const auto before = std::ranges::find(entries_, handle, &Entry::handle);
            const bool known = before != entries_.end();
            auto &node = *screen_.toolkit_->elements.find(handle);
            if (!known) {
                node.set(Prop::password, Value::boolean(true));
                node.focus();
            }
            if (!known || before->dots != typed) {
                node.set(Prop::text, Value::text(std::string(typed, '*')));
            }
            entries.push_back({handle, typed});
        }
        entries_ = std::move(entries);
    }

    void prepare(wayland::Changes &changes) override {
        if (!shown_) {
            if (window_.up_to_date()) {
                shown_ = true;
                screen_.check_hidden();
            } else {
                window_.request_frame(); // comes back here when this one was shown
            }
        }
        if (tree_ == nullptr) {
            changes.solid = plain_color(screen_.unlocker_.status());
            return;
        }
        preparing_ = true;
        hidden_.stop();
        if (std::exchange(paused_, false)) {
            view_->resume();
        }
        show_dots();
        const auto size = window_.pixel_size();
        window_.set_opaque_area({{0, 0, window_.size().width, window_.size().height}});
        tree_->resize(size.width, size.height, static_cast<float>(window_.scale()));
        preparing_ = false;
        for (const auto &area : tree_->update(ui::Clock::now()).areas()) {
            changes.damage.add({area.x, area.y, area.width, area.height});
        }
        screen_.quiet_.start(quiet_time, quiet_slack);
    }
    void paint(const wayland::Frame &frame) override {
        std::vector<paint::Area> areas;
        for (const auto &area : frame.repaint.areas()) {
            areas.push_back({area.x, area.y, area.width, area.height});
        }
        screen_.raster_.begin({frame.pixels, frame.size.width, frame.size.height, frame.stride},
                              areas);
        tree_->paint(screen_.raster_, areas);
        screen_.raster_.end();
        // Whatever the look says, nobody may see the desktop through it. The
        // colors are premultiplied, so this puts them on black.
        for (const auto &area : areas) {
            for (int y = area.y; y < area.y + area.height; ++y) {
                auto *row = frame.pixels + std::ptrdiff_t{y} * frame.stride;
                std::for_each(row + area.x, row + area.x + area.width,
                              [](std::uint32_t &pixel) { pixel |= 0xff000000; });
            }
        }
    }

    void keyboard_focus(bool focused) override {
        focused_ = focused;
        screen_.watch_focus();
        if (tree_ != nullptr) {
            focused ? tree_->keyboard_enter() : tree_->keyboard_leave();
        }
    }
    void keyboard_state(const wayland::KeyboardState &state) override {
        screen_.unlocker_.keyboard(state);
    }
    void key(const wayland::KeyEvent &event) override { screen_.unlocker_.key(event); }

    void request_frame() override {
        if (preparing_) {
            return;
        }
        window_.request_frame();
        if (tree_ != nullptr && !paused_) {
            hidden_.start(hidden_wait, hidden_wait);
        }
    }
    void wake_at(std::optional<ui::Time> time) override {
        if (time) {
            wake_.start(std::max<Loop::Duration>(*time - ui::Clock::now(), {}));
        } else {
            wake_.stop();
        }
    }
    bool handle(ui::Node &, std::uint32_t, const ui::Event &) override { return false; }
    void fill_row(ui::Node &list, std::uint32_t callback, std::size_t index,
                  ui::Node &row) override {
        screen_.look_->fill_row(list, callback, index, row);
    }

    Screen &screen_;
    std::string name_;
    wayland::LockWindow window_;
    Loop::Timer wake_, hidden_;
    std::unique_ptr<ui::Tree> tree_;
    std::unique_ptr<Look::View> view_;
    std::vector<Entry> entries_;
    bool focused_ = false;
    bool preparing_ = false;
    bool paused_ = false;
    bool shown_ = false;
};

Screen::Screen(wayland::Connection &connection, Options options)
    : loop_(connection.loop()), options_(std::move(options)), connection_(connection),
      unlocker_(loop_, options_.auth_program,
                {.changed = [this] { show_status(); },
                 .unlock = [this] { unlock(); },
                 .stuck = [this] { use_built_in_look(); }},
                options_.patience),
      quiet_(loop_,
             [this] {
                 raster_.shrink();
                 if (text_ != nullptr) {
                     text_->shrink();
                 }
             }),
      replace_(loop_, [this] { replace_look(); }), unfocused_(loop_, [this] { regain_focus(); }),
      hidden_(loop_, [this] { tell_locked(); }) {
    const auto keep = [&](auto listener) {
        listeners_.push_back(std::make_shared<decltype(listener)>(std::move(listener)));
    };
    keep(connection.on_ready.listen([this] { lock(); }));
    keep(connection.on_problem.listen([this](const Error &error) {
        report(error);
        // The look may have used up all files or memory. Without it, they are free.
        use_built_in_look();
    }));
    keep(connection.on_lost.listen([this](const Error &error) {
        report(error);
        end(End::lost);
    }));
    keep(connection.on_monitor_added.listen([this](const wayland::Monitor &monitor) {
        if (lock_ != nullptr) {
            add_monitor(monitor);
        }
    }));
    keep(connection.on_monitor_removed.listen([this](const wayland::Monitor &monitor) {
        std::erase_if(monitors_, [&](const auto &item) { return item->name() == monitor.name; });
        watch_focus();
    }));
    keep(connection.on_keyboard_changed.listen([this] { watch_focus(); }));
}

Screen::~Screen() {
    // Windows go before the lock and the elements, those before the look.
    monitors_.clear();
    look_.reset();
}

void Screen::lock() {
    auto lock =
        wayland::SessionLock::request(connection_, {.locked =
                                                        [this] {
                                                            hidden_.start(hidden_limit);
                                                            check_hidden();
                                                        },
                                                    .finished = [this] { end(End::refused); }});
    if (!lock) {
        report(lock.error());
        return end(End::refused);
    }
    lock_ = std::move(*lock);
    if (options_.asked) {
        options_.asked();
    }
    if (auto text = text::Engine::create()) {
        text_ = std::move(*text);
        toolkit_ = std::make_unique<shell::Toolkit>(
            loop_, *text_, options_.images,
            [this](const std::string &message) { report({.message = message}); });
        if (options_.look) {
            look_ = options_.look(*toolkit_);
        }
        if (look_ == nullptr) {
            look_ = built_in_look(loop_);
            plain_ = true;
        }
        look_->update(unlocker_.status());
    } else {
        report(text.error());
    }
    for (const auto &monitor : connection_.monitors()) {
        add_monitor(*monitor);
    }
}

void Screen::unlock() {
    // The password and somebody who may unlock without it can come together.
    if (std::exchange(unlocking_, true) || ended_) {
        return;
    }
    lock_->unlock([this] { end(End::unlocked); });
}

void Screen::add_monitor(const wayland::Monitor &monitor) {
    monitors_.push_back(std::make_unique<Monitor>(*this, monitor));
    if (const auto shown = monitors_.back()->show(); !shown) {
        report(shown.error());
    }
    watch_focus();
}

// Some compositors say that the session is locked a moment before the desktop is
// gone. When we have been on every monitor, it really is.
void Screen::check_hidden() {
    if (lock_ != nullptr && lock_->locked() && std::ranges::all_of(monitors_, &Monitor::shown)) {
        tell_locked();
    }
}

void Screen::tell_locked() {
    hidden_.stop();
    if (!std::exchange(told_, true) && options_.locked) {
        options_.locked();
    }
}

// One of our windows must have the keyboard at any time, or nobody can type the
// password. Sway takes it away when another monitor is unplugged, and does not
// give it back by itself.
void Screen::watch_focus() {
    const bool focused = std::ranges::any_of(monitors_, &Monitor::focused);
    if (focused) {
        focus_tries_ = 0;
    }
    if (focused || monitors_.empty() || !connection_.has_keyboard()) {
        unfocused_.stop();
        waiting_ = false;
    } else if (!std::exchange(waiting_, true)) {
        // Longer every time, in case it does not help.
        unfocused_.start(focus_wait * (1U << std::min<std::size_t>(focus_tries_, 7)));
    }
}

// Compositors give the keyboard to a lock window when it appears.
void Screen::regain_focus() {
    waiting_ = false;
    auto &monitor = *monitors_[focus_tries_++ % monitors_.size()];
    monitor.hide();
    if (const auto shown = monitor.show(); !shown) {
        report(shown.error());
    }
    watch_focus();
}

void Screen::show_status() {
    if (look_ != nullptr) {
        look_->update(unlocker_.status());
    }
    for (const auto &monitor : monitors_) {
        monitor->update(unlocker_.status());
    }
}

void Screen::use_built_in_look() {
    if (!plain_) {
        replace_.start({});
    }
}

void Screen::replace_look() {
    if (look_ == nullptr || std::exchange(plain_, true)) {
        return;
    }
    for (const auto &monitor : monitors_) {
        monitor->empty();
    }
    look_ = built_in_look(loop_);
    for (const auto &monitor : monitors_) {
        if (const auto *place = connection_.monitor(monitor->name())) {
            monitor->fill(*place);
        }
    }
}

void Screen::report(const Error &error) const {
    if (options_.problem) {
        options_.problem(error);
    }
}

void Screen::end(End end) {
    if (!std::exchange(ended_, true)) {
        options_.ended(end);
    }
}

} // namespace minnow::lock
