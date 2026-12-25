#pragma once

#include "desktop/channel.hpp"
#include "desktop/compositor.hpp"

namespace minnow::desktop {

// Like Channel::connect, but refuses if another process listens there.
Result<std::unique_ptr<Channel>> connect_channel(Loop &loop, const Compositor::Address &address,
                                                 Channel::Framing framing,
                                                 Channel::Handler handler);

Result<std::unique_ptr<Compositor>> connect_seaside(Loop &loop, const Compositor::Address &address,
                                                    Compositor::Handler handler);
Result<std::unique_ptr<Compositor>> connect_sway(Loop &loop, const Compositor::Address &address,
                                                 Compositor::Handler handler);
Result<std::unique_ptr<Compositor>> connect_niri(Loop &loop, const Compositor::Address &address,
                                                 Compositor::Handler handler);
Result<std::unique_ptr<Compositor>> connect_hyprland(Loop &loop, const Compositor::Address &address,
                                                     Compositor::Handler handler);

} // namespace minnow::desktop
