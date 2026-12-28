#include <wayland-util.h>

// The cursor protocol can name a drawing tablet, so its code needs this. We never do, and all of
// the real one, with its many requests and events, would cost memory in every process.
const struct wl_interface zwp_tablet_tool_v2_interface = {
    "zwp_tablet_tool_v2", 1, 0, NULL, 0, NULL};
