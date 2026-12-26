#pragma once

#include "desktop/desktop.hpp"
#include "wayland/connection.hpp"

#include <functional>
#include <memory>
#include <string>
#include <vector>

struct ext_workspace_manager_v1;
struct wl_output;

namespace minnow::desktop {

// The workspaces, from ext_workspace_v1.
class WorkspaceList {
  public:
    // Null if the compositor does not have the protocol. Calls back when
    // workspaces came, went, or got another name or monitor.
    static std::unique_ptr<WorkspaceList> create(Desktop &desktop, wayland::Connection &connection,
                                                 std::function<void()> changed);
    ~WorkspaceList();
    WorkspaceList(const WorkspaceList &) = delete;
    WorkspaceList &operator=(const WorkspaceList &) = delete;

    // The same as WindowList::stop().
    void stop(std::function<void()> finished);

    void activate(const Workspace &workspace);

  private:
    struct Group;
    struct Item;
    struct Events;

    WorkspaceList(Desktop &desktop, wayland::Connection &connection,
                  ext_workspace_manager_v1 *manager, std::function<void()> changed);
    void show();

    Desktop &desktop_;
    wayland::Connection &connection_;
    std::function<void()> changed_;
    wayland::Owned<ext_workspace_manager_v1> manager_;
    std::vector<std::unique_ptr<Group>> groups_;
    // Those at the end were created last.
    std::vector<std::unique_ptr<Item>> items_;
    // The compositor has described everything at least once.
    bool complete_ = false;
    std::function<void()> finished_;
    Signal<const wayland::Monitor &>::Listener monitor_added_, monitor_removed_;
};

} // namespace minnow::desktop
