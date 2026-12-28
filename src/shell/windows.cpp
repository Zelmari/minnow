#include "shell/windows.hpp"

#include <algorithm>
#include <utility>

namespace minnow::shell {
namespace {

using namespace std::chrono_literals;

// A compositor may close a bar without a reason, for example around suspend.
// Showing it again helps then, but it must not become a fight.
constexpr int most_retries = 5;
constexpr auto retry_delay = 1s;
constexpr auto forgive_after = 60s;

const api::MonitorChoice *monitor_choice(const script::Window &window) {
    if (const auto *bar = std::get_if<api::BarOptions>(&window.options())) {
        return &bar->monitor;
    }
    if (const auto *panel = std::get_if<api::PanelOptions>(&window.options())) {
        return &panel->monitor;
    }
    return nullptr;
}

} // namespace

std::vector<std::string> chosen_monitors(const wayland::Connection &connection,
                                         const api::MonitorChoice &choice) {
    if (choice.kind == api::MonitorChoice::focused) {
        // Without any monitor there is no place for it now.
        return connection.monitors().empty() ? std::vector<std::string>{}
                                             : std::vector<std::string>{""};
    }
    std::vector<std::string> names;
    for (const auto &monitor : connection.monitors()) {
        if (choice.kind == api::MonitorChoice::all ||
            std::ranges::contains(choice.names, monitor->name) ||
            std::ranges::contains(choice.names, monitor->description)) {
            names.push_back(monitor->name);
        }
    }
    return names;
}

Windows::Windows(Screen &screen, std::function<void(const std::string &)> problem)
    : screen_(screen), problem_(std::move(problem)),
      retry_(screen.toolkit().loop, [this] { retry(); }),
      hook_(screen.toolkit().loop.on_prepare([this] { update(); })) {
    auto &connection = screen.connection();
    const auto changed = [this](const wayland::Monitor &) { monitors_changed(); };
    added_ = connection.on_monitor_added.listen(changed);
    changed_ = connection.on_monitor_changed.listen(changed);
    removed_ = connection.on_monitor_removed.listen(changed);
}

Windows::~Windows() {
    end();
}

Windows::Entry *Windows::find(const script::Window &window) noexcept {
    const auto found =
        std::ranges::find(entries_, &window, [](const auto &entry) { return entry->window; });
    return found == entries_.end() ? nullptr : found->get();
}

Windows::Entry *Windows::find(std::string_view id) noexcept {
    const auto found = std::ranges::find_if(
        entries_, [&](const auto &entry) { return entry->window && entry->window->id() == id; });
    return found == entries_.end() ? nullptr : found->get();
}

void Windows::refresh() {
    stale_ = true;
    screen_.toolkit().loop.defer([] {}); // the hook has to run again
}

void Windows::monitors_changed() {
    for (auto &entry : entries_) {
        entry->lost = false;
        entry->retries = 0;
    }
    refresh();
}

void Windows::added(script::Window &window) {
    const Untracked untracked;
    if (window.kind() == script::WindowKind::lock_screen) {
        window.complain("the lock screen belongs into a file of its own, lock.lua. The program "
                        "minnow-lock shows it",
                        {});
        return;
    }
    auto entry = std::make_unique<Entry>(&window);
    entry->open_at_first = window.is_open();
    entries_.push_back(std::move(entry));
    refresh();
}

void Windows::changed(script::Window & /*window*/) {
    refresh();
}

// This can come from anywhere, also from a handler inside of the window. So its
// content ends now, and the rest a little later.
void Windows::removed(script::Window &window) noexcept {
    if (auto *entry = find(window)) {
        entry->window = nullptr;
        for (auto &place : entry->places) {
            if (place.scene) {
                place.scene->stop();
            }
            if (place.view) {
                place.view->forget();
                static_cast<ConfigScene *>(place.view->scene())->stop();
            }
        }
        refresh();
    }
}

void Windows::end() noexcept {
    live_ = false;
    for (auto &entry : std::exchange(entries_, {})) {
        for (auto &place : entry->places) {
            if (place.view) {
                static_cast<ConfigScene *>(place.view->scene())->stop();
                place.view->forget();
                place.view->hide();
                screen_.retire(std::move(place.view));
            }
        }
    }
}

std::vector<std::string> Windows::monitors(script::Window &window) const {
    if (!window.is_open()) {
        return {};
    }
    const auto *choice = monitor_choice(window);
    return chosen_monitors(screen_.connection(),
                           choice ? *choice : api::MonitorChoice{api::MonitorChoice::focused});
}

std::unique_ptr<ConfigScene> Windows::make_scene(const Entry &entry, const std::string &monitor) {
    const auto &connection = screen_.connection();
    const auto *found = connection.monitor(monitor.empty() ? screen_.likely_monitor() : monitor);
    return std::make_unique<ConfigScene>(screen_.toolkit(), *engine_, *entry.window,
                                         found ? *found : wayland::Monitor{});
}

void Windows::prepare(Windows *previous) {
    // Content can add more windows.
    for (std::size_t i = 0; i < entries_.size(); ++i) {
        auto &entry = *entries_[i];
        if (!entry.window || entry.window->kind() == script::WindowKind::popup) {
            continue; // popups need an element that is on screen
        }
        const auto *old = previous ? previous->find(entry.window->id()) : nullptr;
        if (old && old->window->is_open() != old->open_at_first) {
            // Fails if the config alone decides whether it is open.
            static_cast<void>(old->window->is_open() ? entry.window->open()
                                                     : entry.window->close());
        }
        for (auto &monitor : monitors(*entry.window)) {
            auto scene = make_scene(entry, monitor);
            if (!entry.window) {
                break;
            }
            entry.places.push_back({.monitor = std::move(monitor), .scene = std::move(scene)});
        }
    }
}

void Windows::show(Windows *previous) {
    live_ = true;
    stale_ = true;
    previous_ = previous;
    update();
    previous_ = nullptr;
}

std::unique_ptr<ConfigView> Windows::take(script::Window &window, const std::string &monitor) {
    if (!previous_) {
        return nullptr;
    }
    auto *entry = previous_->find(window.id());
    if (!entry || entry->window->kind() != window.kind()) {
        return nullptr;
    }
    const auto place = std::ranges::find(entry->places, monitor, &Place::monitor);
    if (place == entry->places.end() || !place->view || !place->view->window().visible()) {
        return nullptr;
    }
    auto view = std::move(place->view);
    entry->places.erase(place);
    return view;
}

void Windows::update() {
    if (!live_ || updating_) {
        return;
    }
    follow_anchors();
    if (!std::exchange(stale_, false)) {
        return;
    }
    updating_ = true;
    for (std::size_t i = 0; i < entries_.size(); ++i) {
        update(*entries_[i]);
    }
    std::erase_if(entries_, [](const auto &entry) { return !entry->window; });
    updating_ = false;
}

void Windows::update(Entry &entry) {
    auto wanted = entry.window ? monitors(*entry.window) : std::vector<std::string>{};
    if (entry.lost || entry.retries > most_retries) {
        // Windows that are there may stay.
        std::erase_if(wanted, [&](const auto &monitor) {
            return !std::ranges::contains(entry.places, monitor, &Place::monitor);
        });
    }
    // Closed ones first: they may make room for others.
    for (std::size_t i = 0; i < entry.places.size();) {
        auto &place = entry.places[i];
        if (std::ranges::contains(wanted, place.monitor)) {
            ++i;
            continue;
        }
        if (place.view && place.view->window().visible() && entry.window) {
            if (!std::exchange(place.closing, true)) {
                place.view->close(); // may erase the place at once
            }
            if (i < entry.places.size() && &entry.places[i] == &place && place.closing) {
                ++i;
            }
            continue;
        }
        if (place.view) {
            place.view->hide();
            screen_.retire(std::move(place.view));
        }
        entry.places.erase(entry.places.begin() + static_cast<std::ptrdiff_t>(i));
    }
    for (auto &monitor : wanted) {
        auto place = std::ranges::find(entry.places, monitor, &Place::monitor);
        if (place == entry.places.end()) {
            entry.places.push_back({.monitor = std::move(monitor)});
            place = std::prev(entry.places.end());
        }
        open(entry, *place);
        if (!entry.window) {
            return; // its own content has removed it
        }
    }
    std::erase_if(entry.places, [](const Place &place) { return !place.view; });
}

void Windows::open(Entry &entry, Place &place) {
    place.closing = false;
    if (place.view) {
        if (place.view->window().visible()) {
            static_cast<void>(place.view->show()); // it may be fading out
            place.view->rearrange();
        }
        return;
    }
    if (auto view = take(*entry.window, place.monitor)) {
        view->take_over(*this, *entry.window);
        place.view = std::move(view);
        place.view->set_scene(place.scene ? std::move(place.scene)
                                          : make_scene(entry, place.monitor));
        place.view->rearrange();
        return;
    }
    auto view = ConfigView::create(screen_, *this, *entry.window, place.monitor);
    if (!view) {
        const auto &popup = std::get<api::PopupOptions>(entry.window->options());
        problem_(popup.attach_to.empty()
                     ? "The popup '" + entry.window->id() +
                           "' cannot open, because the element it belongs to is gone"
                     : "The popup '" + entry.window->id() + "' cannot open, because no element " +
                           "with the id '" + popup.attach_to + "' is on screen");
        entry.window->dismiss();
        return;
    }
    if (place.scene) {
        view->set_scene(std::move(place.scene));
    } else {
        auto scene = make_scene(entry, view->monitor());
        if (!entry.window) {
            return;
        }
        view->set_scene(std::move(scene));
    }
    place.view = std::move(view);
    if (const auto shown = place.view->show(); !shown) {
        problem_("The window '" + entry.window->id() +
                 "' cannot be shown: " + shown.error().message);
        screen_.retire(std::move(place.view));
        if (entry.window->kind() == script::WindowKind::popup) {
            entry.window->dismiss(); // usually the window it belongs to has just closed
        } else {
            entry.retries = most_retries + 1;
        }
    }
}

void Windows::view_gone(ConfigView &view, bool by_compositor) {
    for (auto &entry : entries_) {
        const auto place = std::ranges::find(entry->places, &view,
                                             [](const Place &one) { return one.view.get(); });
        if (place == entry->places.end()) {
            continue;
        }
        screen_.retire(std::move(place->view));
        entry->places.erase(place);
        if (!by_compositor || !entry->window) {
            return;
        }
        if (entry->window->kind() == script::WindowKind::popup) {
            entry->window->dismiss(); // a click elsewhere
            return;
        }
        // Usually its monitor is going away, and the news of that is on its way.
        entry->lost = true;
        retry_.start(retry_delay);
        return;
    }
}

void Windows::retry() {
    const auto now = Loop::Clock::now();
    for (auto &entry : entries_) {
        if (!entry->window || !std::exchange(entry->lost, false) ||
            monitors(*entry->window).size() == entry->places.size()) {
            continue;
        }
        entry->retries = now - entry->retried_at > forgive_after ? 1 : entry->retries + 1;
        entry->retried_at = now;
        if (entry->retries > most_retries) {
            problem_("The compositor keeps closing the window '" + entry->window->id() + "'");
        }
        refresh();
    }
}

void Windows::view_failed(ConfigView &view, const Error &error) {
    problem_("The window '" + (view.described() ? view.described()->id() : std::string()) +
             "' cannot change: " + error.message);
}

// Popups move together with the element they belong to.
void Windows::follow_anchors() {
    for (const auto &entry : entries_) {
        if (!entry->window || entry->window->kind() != script::WindowKind::popup) {
            continue;
        }
        for (const auto &place : entry->places) {
            if (place.view && !place.closing) {
                place.view->rearrange();
            }
        }
    }
}

std::vector<Windows::Shown> Windows::shown() const {
    std::vector<Shown> result;
    for (const auto &entry : entries_) {
        for (const auto &place : entry->places) {
            if (entry->window && place.view && place.view->window().visible()) {
                result.push_back({*entry->window, *place.view});
            }
        }
    }
    return result;
}

} // namespace minnow::shell
