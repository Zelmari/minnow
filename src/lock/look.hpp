#pragma once

#include "base/error.hpp"
#include "base/loop.hpp"
#include "lock/unlocker.hpp"
#include "ui/tree.hpp"
#include "wayland/monitor.hpp"

#include <memory>

namespace minnow::lock {

// What the lock screen looks like. It only gets the Status, and elements to put
// on the screen. Whatever it does, it cannot reach the password: a text entry in
// it only shows dots, which the Screen puts there.
class Look {
  public:
    // One monitor. The elements belong to their tree, which outlives this.
    class View {
      public:
        virtual ~View() = default;
        virtual void update(const Status & /*status*/) {}
        // Nobody can see it, for example because the monitor is off. Until
        // resume() nothing needs to be up to date, so nothing should wake up.
        // A new view is visible.
        virtual void pause() {}
        virtual void resume() {}
    };

    virtual ~Look() = default;
    // Fills the empty root of a tree. root is a column as large as the monitor.
    virtual std::unique_ptr<View> show(ui::Node &root, const wayland::Monitor &monitor) = 0;
    // Before the views hear of it.
    virtual void update(const Status & /*status*/) {}
    // Elements call this for the rows of a list.
    virtual void fill_row(ui::Node & /*list*/, std::uint32_t /*callback*/, std::size_t /*index*/,
                          ui::Node & /*row*/) {}
};

// The look without a config: a clock, the entry, and what is going on.
std::unique_ptr<Look> built_in_look(Loop &loop);

} // namespace minnow::lock
