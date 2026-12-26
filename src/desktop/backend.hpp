#pragma once

#include "desktop/compositor.hpp"
#include "desktop/desktop.hpp"
#include "desktop/details.hpp"
#include "desktop/identifier_list.hpp"
#include "desktop/window_list.hpp"
#include "desktop/workspace_list.hpp"

#include <array>
#include <memory>
#include <vector>

namespace minnow::desktop {

// Fills a Desktop from the standard Wayland protocols, and adds what they lack
// from the socket of the compositor, if it is one that Minnow knows. Destroy it
// before the connection and the desktop.
class WaylandBackend final : public Desktop::Backend {
  public:
    // The variables are those of the environment, unless a test says otherwise.
    WaylandBackend(Desktop &desktop, wayland::Connection &connection,
                   const Compositor::GetVariable &variable = {});
    ~WaylandBackend() override;
    WaylandBackend(const WaylandBackend &) = delete;
    WaylandBackend &operator=(const WaylandBackend &) = delete;

    void start(Desktop::Part part) override;
    void stop(Desktop::Part part) noexcept override;
    void focus(Window &window) override;
    void close(Window &window) override;
    void set_minimized(Window &window, bool minimized) override;
    void set_maximized(Window &window, bool maximized) override;
    void set_fullscreen(Window &window, bool fullscreen) override;
    void move(Window &window, Workspace &workspace) override;
    void activate(Workspace &workspace) override;
    Result<std::shared_ptr<void>> take_picture(Window &window, int width, int height,
                                               Desktop::PictureTaken done) override;

  private:
    bool &running(Desktop::Part part) noexcept { return running_[static_cast<std::size_t>(part)]; }
    void begin();
    void find_compositor();
    void show_features();
    template <typename List> void retire(std::unique_ptr<List> list);

    Desktop &desktop_;
    wayland::Connection &connection_;
    std::vector<Compositor::Address> addresses_;
    // As the environment says, and checked before the first use.
    Compositor::Address compositor_;
    bool checked_ = false;
    std::array<bool, 3> running_{};
    std::unique_ptr<WindowList> windows_;
    std::unique_ptr<WorkspaceList> workspaces_;
    std::unique_ptr<IdentifierList> identifiers_;
    std::unique_ptr<Details> details_;
    // Lists that wait for the compositor to confirm that they have stopped.
    std::vector<std::shared_ptr<void>> retired_;
    Signal<>::Listener ready_;
    Signal<const Error &>::Listener lost_;
    Signal<const wayland::Connection::Global &>::Listener added_, removed_;
};

} // namespace minnow::desktop
