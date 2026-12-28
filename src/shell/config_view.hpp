#pragma once

#include "script/window.hpp"
#include "shell/config_scene.hpp"
#include "shell/placement.hpp"
#include "shell/view.hpp"

#include <memory>
#include <optional>
#include <string>

namespace minnow::shell {

class ConfigView;

// Told by windows of a config what happens to them.
class ConfigViewOwner {
  public:
    // It is hidden. The owner destroys it with Screen::retire().
    virtual void view_gone(ConfigView &view, bool by_compositor) = 0;
    virtual void view_failed(ConfigView &view, const Error &error) = 0;

  protected:
    ~ConfigViewOwner() = default;
};

// A window that a config describes, on one monitor.
class ConfigView : public View {
  public:
    // monitor: empty if the compositor chooses one. Popups need a visible parent.
    static std::unique_ptr<ConfigView> create(Screen &screen, ConfigViewOwner &owner,
                                              script::Window &window, std::string monitor);

    // After a reload, the window of the new config with the same id and monitor
    // moves in. The kind of window has to be the same.
    void take_over(ConfigViewOwner &owner, script::Window &window);
    // The config has no such window any more.
    void forget() noexcept { described_ = nullptr; }
    // Null after forget().
    script::Window *described() const noexcept { return described_; }
    script::WindowKind kind() const noexcept { return kind_; }

    std::string monitor() const override { return monitor_; }

  protected:
    ConfigView(Screen &screen, ConfigViewOwner &owner, script::Window &window, std::string monitor);
    void check(const Result<void> &result);
    Measure measure();
    // Closes it because of a click somewhere else, unless that was on the button
    // that opens and closes it.
    void close_for_click(const View &where, const ui::Node *element);
    // Whether it opens near the button that opens it.
    virtual bool moves_to_click() const { return false; }

    bool wants_blur() const override;
    void gone(bool by_compositor) override { owner_->view_gone(*this, by_compositor); }

  private:
    void click_ended() override;

    ConfigViewOwner *owner_;
    script::Window *described_;
    std::string monitor_;
    script::WindowKind kind_;
    bool closes_after_click_ = false;
    ui::Handle opened_before_click_;
};

} // namespace minnow::shell
