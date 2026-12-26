#include "desktop/workspace_list.hpp"

#include "base/limits.hpp"
#include "base/utf8.hpp"
#include "ext-workspace-v1-client.h"
#include "wayland/protocols.hpp"

#include <algorithm>
#include <charconv>
#include <span>
#include <tuple>
#include <utility>

namespace minnow::desktop {

using wayland::Callback;

// Everything in these counts from the next "done".
struct WorkspaceList::Group {
    WorkspaceList &list;
    wayland::Owned<ext_workspace_group_handle_v1> handle;
    std::vector<wl_output *> outputs;
};

struct WorkspaceList::Item {
    WorkspaceList &list;
    // Null once it is removed.
    wayland::Owned<ext_workspace_handle_v1> handle;
    // Null until the first "done".
    Workspace *workspace = nullptr;
    Group *group = nullptr;
    std::string name;
    std::vector<std::uint32_t> coordinates;
    std::uint32_t state = 0;
};

namespace {

template <typename T, typename Handle> T *owner(Handle *handle) {
    return handle ? static_cast<T *>(wl_proxy_get_user_data(reinterpret_cast<wl_proxy *>(handle)))
                  : nullptr;
}

} // namespace

struct WorkspaceList::Events {
    static void group(WorkspaceList &self, ext_workspace_group_handle_v1 *handle) {
        wayland::Owned<ext_workspace_group_handle_v1> owned(handle);
        if (!self.finished_) {
            auto &added =
                *self.groups_.emplace_back(std::make_unique<Group>(self, std::move(owned)));
            ext_workspace_group_handle_v1_add_listener(handle, &group_events, &added);
        }
    }

    static void workspace(WorkspaceList &self, ext_workspace_handle_v1 *handle) {
        wayland::Owned<ext_workspace_handle_v1> owned(handle);
        if (!self.finished_) {
            auto &added = *self.items_.emplace_back(std::make_unique<Item>(self, std::move(owned)));
            ext_workspace_handle_v1_add_listener(handle, &item_events, &added);
        }
    }

    static void done(WorkspaceList &self) {
        self.complete_ = true;
        self.show();
    }

    static void finished(WorkspaceList &self) {
        self.manager_.reset();
        if (const auto finished = std::exchange(self.finished_, {})) {
            finished();
        }
    }

    static void output_enter(Group &group, wl_output *output) {
        if (output && !std::ranges::contains(group.outputs, output)) {
            group.outputs.push_back(output);
        }
    }

    static void output_leave(Group &group, wl_output *output) { std::erase(group.outputs, output); }

    static void workspace_enter(Group &group, ext_workspace_handle_v1 *handle) {
        if (auto *item = owner<Item>(handle)) {
            item->group = &group;
        }
    }

    static void workspace_leave(Group &group, ext_workspace_handle_v1 *handle) {
        // It can have entered another group before.
        if (auto *item = owner<Item>(handle); item && item->group == &group) {
            item->group = nullptr;
        }
    }

    static void group_removed(Group &group) {
        auto &self = group.list;
        for (const auto &item : self.items_) {
            if (item->group == &group) {
                item->group = nullptr;
            }
        }
        std::erase_if(self.groups_, [&](const auto &other) { return other.get() == &group; });
    }

    static void name(Item &item, const char *text) { item.name = clean_line(text, limits::name); }

    static void coordinates(Item &item, wl_array *array) {
        const std::span values(static_cast<const std::uint32_t *>(array->data),
                               array->size / sizeof(std::uint32_t));
        item.coordinates.assign(values.begin(), values.end());
    }

    static void state(Item &item, std::uint32_t state) { item.state = state; }

    static void removed(Item &item) { item.handle.reset(); }

    static constexpr ext_workspace_manager_v1_listener manager{
        .workspace_group = Callback<group>::call,
        .workspace = Callback<workspace>::call,
        .done = Callback<done>::call,
        .finished = Callback<finished>::call,
    };
    static constexpr ext_workspace_group_handle_v1_listener group_events{
        .capabilities = wayland::ignore,
        .output_enter = Callback<output_enter>::call,
        .output_leave = Callback<output_leave>::call,
        .workspace_enter = Callback<workspace_enter>::call,
        .workspace_leave = Callback<workspace_leave>::call,
        .removed = Callback<group_removed>::call,
    };
    static constexpr ext_workspace_handle_v1_listener item_events{
        .id = wayland::ignore,
        .name = Callback<name>::call,
        .coordinates = Callback<coordinates>::call,
        .state = Callback<state>::call,
        .capabilities = wayland::ignore,
        .removed = Callback<removed>::call,
    };
};

std::unique_ptr<WorkspaceList> WorkspaceList::create(Desktop &desktop,
                                                     wayland::Connection &connection,
                                                     std::function<void()> changed) {
    auto *manager =
        connection.bind<ext_workspace_manager_v1>(ext_workspace_manager_v1_interface, 1);
    return manager ? std::unique_ptr<WorkspaceList>(
                         new WorkspaceList(desktop, connection, manager, std::move(changed)))
                   : nullptr;
}

WorkspaceList::WorkspaceList(Desktop &desktop, wayland::Connection &connection,
                             ext_workspace_manager_v1 *manager, std::function<void()> changed)
    : desktop_(desktop), connection_(connection), changed_(std::move(changed)), manager_(manager) {
    ext_workspace_manager_v1_add_listener(manager, &Events::manager, this);
    monitor_added_ = connection.on_monitor_added.listen([this](const wayland::Monitor &) {
        if (complete_) {
            show();
        }
    });
    monitor_removed_ =
        connection.on_monitor_removed.listen([this](const wayland::Monitor &monitor) {
            for (const auto &group : groups_) {
                std::erase(group->outputs, monitor.output);
            }
            if (complete_) {
                show();
            }
        });
}

WorkspaceList::~WorkspaceList() = default;

void WorkspaceList::show() {
    bool changed = false;
    std::erase_if(items_, [&](const auto &item) {
        if (!item->handle && item->workspace) {
            desktop_.remove(*item->workspace);
            changed = true;
        }
        return !item->handle;
    });
    for (const auto &item : items_) {
        if (!item->workspace) {
            item->workspace = &desktop_.add_workspace();
            changed = true;
        }
        auto &workspace = *item->workspace;
        std::vector<std::string> monitors;
        if (item->group) {
            for (const auto *output : item->group->outputs) {
                if (const auto *monitor = connection_.monitor(output)) {
                    monitors.push_back(monitor->name);
                }
            }
        }
        changed |= workspace.name != item->name || workspace.monitors != monitors;
        desktop_.set<&Workspace::name>(workspace, item->name);
        desktop_.set<&Workspace::monitors>(workspace, std::move(monitors));
        desktop_.set<&Workspace::active>(workspace,
                                         (item->state & EXT_WORKSPACE_HANDLE_V1_STATE_ACTIVE) != 0);
        desktop_.set<&Workspace::urgent>(workspace,
                                         (item->state & EXT_WORKSPACE_HANDLE_V1_STATE_URGENT) != 0);
        desktop_.set<&Workspace::hidden>(workspace,
                                         (item->state & EXT_WORKSPACE_HANDLE_V1_STATE_HIDDEN) != 0);
    }

    // Sway sends no coordinates. Its own bar goes by the number at the start of
    // the name, then by age.
    const auto place = [&](const Item *item) {
        const auto group = std::ranges::find(groups_, item->group, &std::unique_ptr<Group>::get);
        std::uint32_t number = 0;
        const auto parsed =
            std::from_chars(item->name.data(), item->name.data() + item->name.size(), number);
        const bool unnumbered = parsed.ec != std::errc();
        return std::tuple<std::ptrdiff_t, bool, const std::vector<std::uint32_t> &, bool,
                          std::uint32_t>(group - groups_.begin(), item->coordinates.empty(),
                                         item->coordinates, unnumbered, number);
    };
    std::vector<const Item *> sorted;
    for (const auto &item : items_) {
        sorted.push_back(item.get());
    }
    std::ranges::stable_sort(sorted, {}, place);
    std::vector<WorkspaceId> ids;
    for (const auto *item : sorted) {
        ids.push_back(item->workspace->id);
    }
    desktop_.sort_workspaces(ids);
    if (changed) {
        changed_();
    }
}

void WorkspaceList::stop(std::function<void()> finished) {
    finished_ = std::move(finished);
    monitor_added_ = {};
    monitor_removed_ = {};
    items_.clear();
    groups_.clear();
    if (manager_) {
        ext_workspace_manager_v1_stop(manager_.get());
    }
}

void WorkspaceList::activate(const Workspace &workspace) {
    const auto place = std::ranges::find(items_, &workspace, &Item::workspace);
    if (place != items_.end() && (*place)->handle) {
        ext_workspace_handle_v1_activate((*place)->handle.get());
        ext_workspace_manager_v1_commit(manager_.get());
    }
}

} // namespace minnow::desktop
