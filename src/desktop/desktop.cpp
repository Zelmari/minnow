#include "desktop/desktop.hpp"

#include <algorithm>
#include <bit>

namespace minnow::desktop {

Desktop::Desktop(Loop &loop) : loop_(loop), text_timer_(loop, [this] { report_text(); }) {}

Desktop::~Desktop() {
    set_backend(nullptr);
}

Desktop::PartService &Desktop::service(Part part) noexcept {
    return part == Part::windows      ? windows_service_
           : part == Part::workspaces ? workspaces_service_
                                      : details_;
}

void Desktop::start(Part part) {
    if (part == Part::details) {
        details_holds_[0] = Source::Hold(windows_service_);
        details_holds_[1] = Source::Hold(workspaces_service_);
    }
    service(part).running = true;
    if (backend_) {
        backend_->start(part);
    }
}

void Desktop::stop(Part part) noexcept {
    service(part).running = false;
    if (backend_) {
        backend_->stop(part);
    }
    clear(part);
    if (part == Part::details) {
        details_holds_[0] = {};
        details_holds_[1] = {};
    }
}

void Desktop::clear(Part part) noexcept {
    switch (part) {
    case Part::windows:
        while (!windows_.empty()) {
            remove(*windows_.back());
        }
        windows_.shrink_to_fit();
        break;
    case Part::workspaces:
        while (!workspaces_.empty()) {
            remove(*workspaces_.back());
        }
        workspaces_.shrink_to_fit();
        break;
    case Part::details:
        for (const auto &window : windows_) {
            set_workspace(*window, WorkspaceId::none);
            set<&Window::attention>(*window, false);
            set<&Window::sandbox>(*window, std::string());
            set<&Window::identifier>(*window, std::string());
        }
        break;
    }
}

void Desktop::set_backend(Backend *backend) {
    if (backend_) {
        for (const auto part : {Part::details, Part::workspaces, Part::windows}) {
            if (service(part).running) {
                backend_->stop(part);
            }
            clear(part);
        }
        for (std::uint8_t i = 0; i < static_cast<std::uint8_t>(Feature::count); ++i) {
            set_supported(static_cast<Feature>(i), false);
        }
    }
    backend_ = backend;
    for (const auto part : {Part::windows, Part::workspaces, Part::details}) {
        if (backend_ && service(part).running) {
            backend_->start(part);
        }
    }
}

std::span<const std::unique_ptr<Window>> Desktop::windows() {
    windows_service_.read(list_field);
    return windows_;
}

std::span<const std::unique_ptr<Workspace>> Desktop::workspaces() {
    workspaces_service_.read(list_field);
    return workspaces_;
}

Window *Desktop::find(WindowId id) noexcept {
    const auto place = std::ranges::lower_bound(windows_, id, {}, &Window::id);
    return place != windows_.end() && (*place)->id == id ? place->get() : nullptr;
}

Workspace *Desktop::find(WorkspaceId id) noexcept {
    const auto place = std::ranges::find(workspaces_, id, &Workspace::id);
    return place != workspaces_.end() ? place->get() : nullptr;
}

Window *Desktop::window(WindowId id) {
    windows_service_.read(alive_field);
    return find(id);
}

Workspace *Desktop::workspace(WorkspaceId id) {
    workspaces_service_.read(alive_field);
    return find(id);
}

Window *Desktop::active_window() {
    windows_service_.read(active_field);
    return find(active_);
}

bool Desktop::supports(Feature feature) {
    const auto number = static_cast<std::uint32_t>(feature);
    features_.read(number);
    return (supported_ >> number & 1) != 0;
}

Source::Hold Desktop::hold(Part part) {
    return Source::Hold(service(part));
}

Result<Window *> Desktop::target(WindowId id, Feature feature, const char *action) {
    // An action is no reason to run an effect again.
    const Untracked untracked;
    if (!backend_ || !supports(feature)) {
        return failure(std::string("This compositor cannot ") + action);
    }
    auto *window = find(id);
    if (!window) {
        return failure("This window is closed");
    }
    return window;
}

Result<void> Desktop::focus(WindowId window) {
    return target(window, Feature::focus, "focus a window").transform([&](Window *target) {
        backend_->focus(*target);
    });
}

Result<void> Desktop::close(WindowId window) {
    return target(window, Feature::focus, "close a window").transform([&](Window *target) {
        backend_->close(*target);
    });
}

Result<void> Desktop::set_minimized(WindowId window, bool minimized) {
    return target(window, Feature::minimize, "minimize a window").transform([&](Window *target) {
        backend_->set_minimized(*target, minimized);
    });
}

Result<void> Desktop::set_maximized(WindowId window, bool maximized) {
    return target(window, Feature::maximize, "maximize a window").transform([&](Window *target) {
        backend_->set_maximized(*target, maximized);
    });
}

Result<void> Desktop::set_fullscreen(WindowId window, bool fullscreen) {
    return target(window, Feature::fullscreen, "make a window fullscreen")
        .transform([&](Window *target) { backend_->set_fullscreen(*target, fullscreen); });
}

Result<void> Desktop::move(WindowId window, WorkspaceId workspace) {
    const Untracked untracked;
    return target(window, Feature::move_window, "move a window to a workspace")
        .and_then([&](Window *target) -> Result<void> {
            auto *place = find(workspace);
            if (!place) {
                return failure("This workspace no longer exists");
            }
            // It may take the details to find out how the compositor names the
            // window, so this starts them for a while.
            details_.read(0);
            backend_->move(*target, *place);
            return {};
        });
}

Result<void> Desktop::activate(WorkspaceId workspace) {
    const Untracked untracked;
    if (!backend_ || !supports(Feature::activate)) {
        return failure("This compositor cannot switch workspaces");
    }
    auto *target = find(workspace);
    if (!target) {
        return failure("This workspace no longer exists");
    }
    backend_->activate(*target);
    return {};
}

Result<std::shared_ptr<void>> Desktop::take_picture(Window &window, int width, int height,
                                                    PictureTaken done) {
    const Untracked untracked;
    if (!backend_ || !supports(Feature::picture)) {
        return failure("This compositor cannot take pictures of windows");
    }
    return backend_->take_picture(window, width, height, std::move(done));
}

void Desktop::set_supported(Feature feature, bool supported) {
    const auto number = static_cast<std::uint32_t>(feature);
    if ((supported_ >> number & 1) != static_cast<std::uint32_t>(supported)) {
        supported_ ^= std::uint32_t{1} << number;
        features_.changed(number);
    }
}

Window &Desktop::add_window() {
    auto &window = *windows_.emplace_back(std::make_unique<Window>());
    window.id = WindowId{++last_id_};
    windows_service_.changed(list_field);
    return window;
}

void Desktop::remove(Window &window) {
    set_workspace(window, WorkspaceId::none);
    set<&Window::active>(window, false);
    const auto id = window.id;
    for (const auto &other : windows_) {
        if (other->parent == id) {
            set<&Window::parent>(*other, WindowId::none);
        }
    }
    window.all_changed();
    windows_.erase(std::ranges::lower_bound(windows_, id, {}, &Window::id));
    windows_service_.changed(list_field);
    windows_service_.changed(alive_field);
}

Workspace &Desktop::add_workspace() {
    auto &workspace = *workspaces_.emplace_back(std::make_unique<Workspace>());
    workspace.id = WorkspaceId{++last_id_};
    workspaces_service_.changed(list_field);
    return workspace;
}

void Desktop::remove(Workspace &workspace) {
    for (const auto id : std::exchange(workspace.windows, {})) {
        set<&Window::workspace>(*find(id), WorkspaceId::none);
    }
    workspace.all_changed();
    workspaces_.erase(std::ranges::find(workspaces_, &workspace, &std::unique_ptr<Workspace>::get));
    workspaces_service_.changed(list_field);
    workspaces_service_.changed(alive_field);
}

void Desktop::sort_workspaces(const std::vector<WorkspaceId> &sorted) {
    const auto place = [&](const std::unique_ptr<Workspace> &workspace) {
        return std::ranges::find(sorted, workspace->id);
    };
    if (!std::ranges::is_sorted(workspaces_, {}, place)) {
        std::ranges::stable_sort(workspaces_, {}, place);
        workspaces_service_.changed(list_field);
    }
    std::uint32_t order = 0;
    const Workspace *previous = nullptr;
    for (const auto &workspace : workspaces_) {
        order = previous && previous->monitors == workspace->monitors ? order + 1 : 1;
        set<&Workspace::order>(*workspace, order);
        previous = workspace.get();
    }
}

void Desktop::set_workspace(Window &window, WorkspaceId workspace) {
    if (window.workspace == workspace) {
        return;
    }
    if (auto *old = find(window.workspace)) {
        std::erase(old->windows, window.id);
        old->changed(field<&Workspace::windows>);
    }
    if (auto *next = find(workspace)) {
        next->windows.insert(std::ranges::upper_bound(next->windows, window.id), window.id);
        next->changed(field<&Workspace::windows>);
    }
    set<&Window::workspace>(window, workspace);
}

void Desktop::active_changed(Window &window) noexcept {
    if (window.active) {
        active_ = window.id;
    } else if (active_ == window.id) {
        active_ = WindowId::none;
    } else {
        return;
    }
    windows_service_.changed(active_field);
}

void Desktop::text_changed(Window &window, Source::Field changed) {
    if (!window.used(changed)) {
        return;
    }
    window.unreported |= static_cast<std::uint8_t>(1U << changed);
    if (text_timer_.running()) {
        return;
    }
    const auto wait = last_text_ + text_pause - Loop::Clock::now();
    if (wait > Loop::Duration::zero()) {
        text_timer_.start(wait);
    } else {
        report_text();
    }
}

void Desktop::report_text() {
    last_text_ = Loop::Clock::now();
    for (const auto &window : windows_) {
        for (auto left = std::exchange(window->unreported, std::uint8_t{0}); left != 0;
             left &= static_cast<std::uint8_t>(left - 1)) {
            window->changed(static_cast<Source::Field>(std::countr_zero(left)));
        }
    }
}

} // namespace minnow::desktop
