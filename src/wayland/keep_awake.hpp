#pragma once

#include "wayland/window.hpp"

#include <memory>

struct zwp_idle_inhibitor_v1;

namespace minnow::wayland {

// As long as this exists, the compositor acts as if somebody used the computer: the
// monitors stay on, and IdleWatch does not run out.
//
// The protocol only counts windows that can be seen. So this has one of its own, a
// single transparent pixel above everything else, and shows it again on another monitor
// if its own goes.
class KeepAwake final : WindowOwner {
  public:
    static Result<std::unique_ptr<KeepAwake>> create(Connection &connection);
    ~KeepAwake();
    KeepAwake(const KeepAwake &) = delete;
    KeepAwake &operator=(const KeepAwake &) = delete;

  private:
    explicit KeepAwake(Connection &connection);
    void show();
    void inhibit();
    void prepare(Changes &changes) override;
    void paint(const Frame &frame) override;
    void closed() override;

    Connection &connection_;
    LayerWindow window_;
    Owned<zwp_idle_inhibitor_v1> inhibitor_;
    Loop::Timer retry_, inhibit_;
    Signal<const Monitor &>::Listener monitor_added_;
};

} // namespace minnow::wayland
