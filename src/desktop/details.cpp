#include "desktop/details.hpp"

#include <algorithm>
#include <map>
#include <utility>

namespace minnow::desktop {

Details::Details(Desktop &desktop, Loop &loop, Compositor::Address address,
                 std::function<void()> gave_up)
    : desktop_(desktop), loop_(loop), address_(std::move(address)), gave_up_(std::move(gave_up)),
      join_(loop, [this] { join(); }), retry_(loop, [this] { connect(); }) {
    connect();
}

void Details::connect() {
    complete_ = false;
    connected_ = Loop::Clock::now();
    auto compositor = Compositor::connect(loop_, address_,
                                          {.changed =
                                               [this] {
                                                   complete_ = true;
                                                   changed();
                                               },
                                           .ended = [this](bool unusable) { ended(unusable); }});
    if (compositor) {
        compositor_ = std::move(*compositor);
    } else {
        ended(false);
    }
}

void Details::ended(bool unusable) {
    compositor_.reset();
    if (Loop::Clock::now() - connected_ >= stable) {
        attempts_ = 0;
    }
    // What is known stays right for the short time until the first attempt.
    if (unusable || attempts_ > 0) {
        forget();
    }
    if (unusable || attempts_ == most_attempts) {
        // This can destroy the details.
        const auto gave_up = std::exchange(gave_up_, {});
        gave_up();
        return;
    }
    retry_.start(first_wait * (1 << attempts_++));
}

void Details::forget() {
    for (const auto &window : desktop_.windows()) {
        desktop_.set_workspace(*window, WorkspaceId::none);
        desktop_.set<&Window::attention>(*window, false);
        desktop_.set<&Window::sandbox>(*window, std::string());
    }
}

const Compositor::Window *Details::find(const Window &window) const noexcept {
    if (!compositor_ || !complete_ || window.identifier.empty()) {
        return nullptr;
    }
    const auto &windows = compositor_->windows();
    const auto place =
        std::ranges::find(windows, window.identifier, &Compositor::Window::identifier);
    return place == windows.end() ? nullptr : &*place;
}

void Details::join() {
    if (!compositor_ || !complete_) {
        return;
    }
    // Workspaces have no common identifier, so they are linked only if nothing
    // else has the same name on the same monitor.
    std::map<std::uint64_t, WorkspaceId> workspaces;
    const auto &others = compositor_->workspaces();
    for (const auto &other : others) {
        if (other.name.empty() || std::ranges::count_if(others, [&](const auto &rival) {
                                      return rival.name == other.name &&
                                             rival.monitor == other.monitor;
                                  }) != 1) {
            continue;
        }
        auto id = WorkspaceId::none;
        bool unique = true;
        for (const auto &workspace : desktop_.workspaces()) {
            if (workspace->name == other.name &&
                (other.monitor.empty() ||
                 std::ranges::contains(workspace->monitors, other.monitor))) {
                unique = id == WorkspaceId::none;
                id = workspace->id;
                if (!unique) {
                    break;
                }
            }
        }
        if (unique) {
            workspaces.emplace(other.key, id);
        }
    }

    for (const auto &window : desktop_.windows()) {
        const auto *found = find(*window);
        const auto workspace =
            found && found->workspace ? workspaces.find(*found->workspace) : workspaces.end();
        desktop_.set_workspace(*window, workspace == workspaces.end() ? WorkspaceId::none
                                                                      : workspace->second);
        desktop_.set<&Window::attention>(*window, found && found->attention);
        desktop_.set<&Window::sandbox>(*window, found ? found->sandbox : std::string());
    }

    std::erase_if(moves_, [&](const Move &move) {
        const auto *window = desktop_.window(move.window);
        const auto *workspace = desktop_.workspace(move.workspace);
        return !window || !workspace || Loop::Clock::now() > move.until ||
               try_move(*window, *workspace);
    });
}

void Details::window_moved() {
    if (compositor_) {
        compositor_->window_shown();
    }
}

bool Details::try_move(const Window &window, const Workspace &workspace) {
    const auto *found = find(window);
    return found && compositor_->move(found->key, workspace.name,
                                      workspace.monitors.empty() ? std::string()
                                                                 : workspace.monitors.front());
}

void Details::move(const Window &window, const Workspace &workspace) {
    if (!try_move(window, workspace)) {
        moves_.push_back({window.id, workspace.id, Loop::Clock::now() + most_patience});
    }
}

} // namespace minnow::desktop
