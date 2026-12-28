#include "desktop/modules.hpp"

#include "base/gpu_reason.hpp"
#include "base/picture.hpp"

#include <algorithm>
#include <utility>

namespace minnow::desktop {
namespace {

// These only pass on what the desktop knows. Reading it there is what makes an
// effect run again, so nothing here says that something has changed.

class WorkspaceObject final : public api::Workspace {
  public:
    WorkspaceObject(Desktop &desktop, desktop::Workspace &workspace)
        : desktop_(desktop), workspace_(workspace) {}

    std::int64_t id() override { return static_cast<std::int64_t>(workspace_.id); }
    std::string name() override { return desktop_.get<&desktop::Workspace::name>(workspace_); }
    std::vector<std::string> monitors() override {
        return desktop_.get<&desktop::Workspace::monitors>(workspace_);
    }
    std::int64_t order() override { return desktop_.get<&desktop::Workspace::order>(workspace_); }
    bool active() override { return desktop_.get<&desktop::Workspace::active>(workspace_); }
    bool urgent() override { return desktop_.get<&desktop::Workspace::urgent>(workspace_); }
    bool hidden() override { return desktop_.get<&desktop::Workspace::hidden>(workspace_); }
    Result<void> activate() override { return desktop_.activate(workspace_.id); }

    desktop::Workspace &model() const noexcept { return workspace_; }

  private:
    Desktop &desktop_;
    desktop::Workspace &workspace_;
};

// The object goes together with the workspace or window it stands for.
template <typename Wrapper, typename Model> Wrapper *object_of(Desktop &desktop, Model &model) {
    if (!model.object) {
        model.object = std::make_unique<Wrapper>(desktop, model);
    }
    return static_cast<Wrapper *>(model.object.get());
}

class WindowObject final : public api::Window {
  public:
    WindowObject(Desktop &desktop, desktop::Window &window) : desktop_(desktop), window_(window) {}

    std::int64_t id() override { return static_cast<std::int64_t>(window_.id); }
    std::string title() override { return desktop_.get<&desktop::Window::title>(window_); }
    std::string app_id() override { return desktop_.get<&desktop::Window::app_id>(window_); }
    api::Workspace *workspace() override {
        auto *found = desktop_.workspace(desktop_.get<&desktop::Window::workspace>(window_));
        return found ? object_of<WorkspaceObject>(desktop_, *found) : nullptr;
    }
    std::vector<std::string> monitors() override {
        return desktop_.get<&desktop::Window::monitors>(window_);
    }
    api::Window *parent() override {
        auto *found = desktop_.window(desktop_.get<&desktop::Window::parent>(window_));
        return found ? object_of<WindowObject>(desktop_, *found) : nullptr;
    }
    bool active() override { return desktop_.get<&desktop::Window::active>(window_); }
    bool minimized() override { return desktop_.get<&desktop::Window::minimized>(window_); }
    Result<void> set_minimized(bool value) override {
        return desktop_.set_minimized(window_.id, value);
    }
    bool maximized() override { return desktop_.get<&desktop::Window::maximized>(window_); }
    Result<void> set_maximized(bool value) override {
        return desktop_.set_maximized(window_.id, value);
    }
    bool fullscreen() override { return desktop_.get<&desktop::Window::fullscreen>(window_); }
    Result<void> set_fullscreen(bool value) override {
        return desktop_.set_fullscreen(window_.id, value);
    }
    bool attention() override { return desktop_.get<&desktop::Window::attention>(window_); }
    std::optional<std::string> sandbox() override {
        const auto &name = desktop_.get<&desktop::Window::sandbox>(window_);
        return name.empty() ? std::nullopt : std::optional(name);
    }
    std::optional<std::string> picture() override { return source(Feature::picture, still_prefix); }
    std::optional<std::string> live_picture() override {
        return source(Feature::live_picture, gpu::live_prefix);
    }
    Result<void> take_picture() override { return desktop_.take_picture(window_.id); }
    Result<void> focus() override { return desktop_.focus(window_.id); }
    Result<void> close() override { return desktop_.close(window_.id); }
    Result<void> move_to(api::Workspace *workspace) override {
        return desktop_.move(window_.id, static_cast<WorkspaceObject *>(workspace)->model().id);
    }

  private:
    // What ui.image knows this window by.
    std::optional<std::string> source(Feature feature, std::string_view prefix) {
        if (!desktop_.supports(feature)) {
            return std::nullopt;
        }
        const auto &identifier = desktop_.get<&desktop::Window::identifier>(window_);
        return identifier.empty() ? std::nullopt : std::optional(std::string(prefix) + identifier);
    }

    Desktop &desktop_;
    desktop::Window &window_;
};

class WindowsModule final : public api::Windows {
  public:
    explicit WindowsModule(Desktop &desktop) : desktop_(desktop) {}

    bool available() override { return desktop_.supports(Feature::windows); }
    std::vector<api::Window *> all() override {
        std::vector<api::Window *> result;
        for (const auto &window : desktop_.windows()) {
            result.push_back(object_of<WindowObject>(desktop_, *window));
        }
        return result;
    }
    api::Window *active() override {
        auto *window = desktop_.active_window();
        return window ? object_of<WindowObject>(desktop_, *window) : nullptr;
    }
    std::vector<api::Window *> on(api::Workspace *workspace) override {
        std::vector<api::Window *> result;
        auto &model = static_cast<WorkspaceObject *>(workspace)->model();
        for (const auto id : desktop_.get<&Workspace::windows>(model)) {
            if (auto *window = desktop_.window(id)) {
                result.push_back(object_of<WindowObject>(desktop_, *window));
            }
        }
        return result;
    }
    bool supports(api::WindowFeature feature) override {
        switch (feature) {
        case api::WindowFeature::focus:
        case api::WindowFeature::close:
            return desktop_.supports(Feature::focus);
        case api::WindowFeature::minimize:
            return desktop_.supports(Feature::minimize);
        case api::WindowFeature::maximize:
            return desktop_.supports(Feature::maximize);
        case api::WindowFeature::fullscreen:
            return desktop_.supports(Feature::fullscreen);
        case api::WindowFeature::move:
            return desktop_.supports(Feature::move_window);
        case api::WindowFeature::workspace:
            return desktop_.supports(Feature::window_workspace);
        case api::WindowFeature::attention:
            return desktop_.supports(Feature::attention);
        case api::WindowFeature::sandbox:
            return desktop_.supports(Feature::sandbox);
        case api::WindowFeature::picture:
            return desktop_.supports(Feature::picture);
        case api::WindowFeature::live_picture:
            return desktop_.supports(Feature::live_picture);
        }
        std::unreachable();
    }

  protected:
    // The desktop starts and stops the parts that are read.
    void start() override {}
    void stop() noexcept override {}

  private:
    Desktop &desktop_;
};

class WorkspacesModule final : public api::Workspaces {
  public:
    explicit WorkspacesModule(Desktop &desktop) : desktop_(desktop) {}

    bool available() override { return desktop_.supports(Feature::workspaces); }
    std::vector<api::Workspace *> all() override {
        std::vector<api::Workspace *> result;
        for (const auto &workspace : desktop_.workspaces()) {
            result.push_back(object_of<WorkspaceObject>(desktop_, *workspace));
        }
        return result;
    }
    std::vector<api::Workspace *> on(std::string_view monitor) override {
        std::vector<api::Workspace *> result;
        for (const auto &workspace : desktop_.workspaces()) {
            if (!desktop_.get<&Workspace::hidden>(*workspace) &&
                std::ranges::contains(desktop_.get<&Workspace::monitors>(*workspace), monitor)) {
                result.push_back(object_of<WorkspaceObject>(desktop_, *workspace));
            }
        }
        return result;
    }

  protected:
    void start() override {}
    void stop() noexcept override {}

  private:
    Desktop &desktop_;
};

} // namespace

std::unique_ptr<api::Windows> make_windows(Desktop &desktop) {
    return std::make_unique<WindowsModule>(desktop);
}

std::unique_ptr<api::Workspaces> make_workspaces(Desktop &desktop) {
    return std::make_unique<WorkspacesModule>(desktop);
}

} // namespace minnow::desktop
