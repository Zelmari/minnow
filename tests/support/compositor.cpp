#include "support/compositor.hpp"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#include <sys/epoll.h>
#include <sys/mman.h>
#include <sys/socket.h>
#include <unistd.h>

#include "cursor-shape-v1-server.h"
#include "ext-background-effect-v1-server.h"
#include "ext-data-control-v1-server.h"
#include "ext-foreign-toplevel-list-v1-server.h"
#include "ext-idle-notify-v1-server.h"
#include "ext-image-capture-source-v1-server.h"
#include "ext-image-copy-capture-v1-server.h"
#include "ext-session-lock-v1-server.h"
#include "fractional-scale-v1-server.h"
#include "idle-inhibit-unstable-v1-server.h"
#include "linux-dmabuf-v1-server.h"
#include "single-pixel-buffer-v1-server.h"
#include "text-input-unstable-v3-server.h"
#include "viewporter-server.h"
#include "wlr-data-control-unstable-v1-server.h"
#include "wlr-output-power-management-unstable-v1-server.h"
#include "xdg-activation-v1-server.h"
#include "xdg-decoration-unstable-v1-server.h"
#include "xdg-output-unstable-v1-server.h"
#include "xdg-shell-server.h"
// A parameter in this one has a name that C++ reserves.
#ifdef __clang__
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wkeyword-macro"
#endif
#define namespace name_space
#include "wlr-layer-shell-unstable-v1-server.h"
#undef namespace
#ifdef __clang__
#pragma clang diagnostic pop
#endif

namespace minnow::test {
namespace {

template <typename T> T *data_of(wl_resource *resource) {
    return static_cast<T *>(wl_resource_get_user_data(resource));
}

// A resource whose destruction takes it out of a list.
void forget(std::vector<wl_resource *> &list, wl_resource *resource) {
    std::erase(list, resource);
}

void destroy(wl_client *, wl_resource *resource) {
    wl_resource_destroy(resource);
}

using Region = std::vector<Area>;

// A buffer of one color.
struct SolidBuffer {
    std::uint32_t color;
};

const struct wl_buffer_interface solid_buffer_impl{.destroy = destroy};

struct Pixels {
    Size size;
    int stride = 0;
    std::vector<std::uint32_t> copy;
};

// A picture from a GPU.
struct Dmabuf {
    Compositor &compositor;
    Fd file{};
    Size size{};
    std::uint32_t offset = 0, stride = 0;
    std::uint64_t modifier = 0;
};

constexpr std::uint32_t argb8888 = 0x34325241, xrgb8888 = 0x34325258;
const struct wl_buffer_interface dmabuf_impl{.destroy = destroy};

Pixels pixels_of(const Dmabuf &dmabuf) {
    Pixels result;
    result.size = dmabuf.size;
    const auto width = static_cast<std::size_t>(dmabuf.size.width);
    result.copy.resize(width * static_cast<std::size_t>(dmabuf.size.height));
    for (int y = 0; y < dmabuf.size.height; ++y) {
        const auto row = static_cast<std::size_t>(y);
        if (pread(dmabuf.file.get(), result.copy.data() + row * width, width * 4,
                  static_cast<off_t>(dmabuf.offset + row * dmabuf.stride)) !=
            static_cast<ssize_t>(width * 4)) {
            std::abort();
        }
    }
    return result;
}

bool is_solid(wl_resource *buffer) {
    return wl_resource_instance_of(buffer, &wl_buffer_interface, &solid_buffer_impl) != 0;
}

Pixels pixels_of(wl_resource *buffer) {
    Pixels result;
    if (is_solid(buffer)) {
        result.size = {1, 1};
        result.copy = {data_of<SolidBuffer>(buffer)->color};
        return result;
    }
    if (wl_resource_instance_of(buffer, &wl_buffer_interface, &dmabuf_impl) != 0) {
        return pixels_of(*data_of<Dmabuf>(buffer));
    }
    auto *memory = wl_shm_buffer_get(buffer);
    result.size = {wl_shm_buffer_get_width(memory), wl_shm_buffer_get_height(memory)};
    result.copy.resize(static_cast<std::size_t>(result.size.width) *
                       static_cast<std::size_t>(result.size.height));
    wl_shm_buffer_begin_access(memory);
    const auto *data = static_cast<const std::uint8_t *>(wl_shm_buffer_get_data(memory));
    for (int y = 0; y < result.size.height; ++y) {
        std::memcpy(result.copy.data() + std::ptrdiff_t{y} * result.size.width,
                    data + std::ptrdiff_t{y} * wl_shm_buffer_get_stride(memory),
                    static_cast<std::size_t>(result.size.width) * 4);
    }
    wl_shm_buffer_end_access(memory);
    return result;
}

} // namespace

// Monitors

Size Output::logical() const {
    const bool sideways = (transform & 1) != 0;
    const Size turned = sideways ? Size{mode.height, mode.width} : mode;
    const auto side = [this](int pixels) {
        return static_cast<int>(std::lround(pixels * 120.0 / scale));
    };
    return {side(turned.width), side(turned.height)};
}

void Output::describe(wl_resource *resource) const {
    const auto version = wl_resource_get_version(resource);
    wl_output_send_geometry(resource, x, y, 600, 340, 0, "Minnow", "Test", transform);
    wl_output_send_mode(resource, WL_OUTPUT_MODE_CURRENT, mode.width, mode.height, 59951);
    if (version >= 2) {
        wl_output_send_scale(resource, static_cast<int>((scale + 119) / 120));
    }
    if (version >= 4) {
        wl_output_send_name(resource, name.c_str());
        wl_output_send_description(resource, ("Test monitor " + name).c_str());
    }
    if (version >= 2) {
        wl_output_send_done(resource);
    }
}

void Output::describe_details(wl_resource *resource) const {
    zxdg_output_v1_send_logical_position(resource, x, y);
    zxdg_output_v1_send_logical_size(resource, logical().width, logical().height);
    if (wl_resource_get_version(resource) >= 2) {
        zxdg_output_v1_send_name(resource, name.c_str());
    }
    if (wl_resource_get_version(resource) < 3) {
        zxdg_output_v1_send_done(resource);
    }
}

void Output::send() const {
    for (auto *resource : details) {
        describe_details(resource);
    }
    for (auto *resource : resources) {
        describe(resource);
    }
}

// Popups

Area Positioner::place() const {
    const auto along = [](std::uint32_t side, bool start, bool end, int from, int length) {
        (void)side;
        return start ? from : end ? from + length : from + length / 2;
    };
    // top 1, bottom 2, left 3, right 4, top left 5, bottom left 6, top right 7,
    // bottom right 8
    const auto left = [](std::uint32_t side) { return side == 3 || side == 5 || side == 6; };
    const auto right = [](std::uint32_t side) { return side == 4 || side == 7 || side == 8; };
    const auto top = [](std::uint32_t side) { return side == 1 || side == 5 || side == 7; };
    const auto bottom = [](std::uint32_t side) { return side == 2 || side == 6 || side == 8; };
    const int point_x =
        along(anchor, left(anchor), right(anchor), anchor_rect.x, anchor_rect.width);
    const int point_y =
        along(anchor, top(anchor), bottom(anchor), anchor_rect.y, anchor_rect.height);
    const int x = left(gravity)    ? point_x - size.width
                  : right(gravity) ? point_x
                                   : point_x - size.width / 2;
    const int y = top(gravity)      ? point_y - size.height
                  : bottom(gravity) ? point_y
                                    : point_y - size.height / 2;
    return {x + offset_x, y + offset_y, size.width, size.height};
}

// Surfaces

Size Surface::size() const {
    return destination.empty() ? Size{pixels.width / buffer_scale, pixels.height / buffer_scale}
                               : destination;
}

std::uint32_t Surface::pixel(int x, int y) const {
    return content.at(static_cast<std::size_t>(y) * static_cast<std::size_t>(pixels.width) +
                      static_cast<std::size_t>(x));
}

void Surface::configure(Size size) {
    configured = size;
    const auto serial = compositor.serial();
    sizes[serial] = size;
    places[serial] = positioner.place();
    configures.push_back(serial);
    const auto width = static_cast<std::uint32_t>(size.width);
    const auto height = static_cast<std::uint32_t>(size.height);
    switch (role) {
    case Role::layer:
        zwlr_layer_surface_v1_send_configure(role_resource, serial, width, height);
        break;
    case Role::lock:
        ext_session_lock_surface_v1_send_configure(role_resource, serial, width, height);
        break;
    case Role::popup: {
        auto place = positioner.place();
        xdg_popup_send_configure(role_resource, place.x, place.y, size.width, size.height);
        xdg_surface_send_configure(shell_resource, serial);
        break;
    }
    case Role::toplevel: {
        wl_array states;
        wl_array_init(&states);
        *static_cast<std::uint32_t *>(wl_array_add(&states, sizeof(std::uint32_t))) =
            XDG_TOPLEVEL_STATE_ACTIVATED;
        xdg_toplevel_send_configure(role_resource, size.width, size.height, &states);
        wl_array_release(&states);
        xdg_surface_send_configure(shell_resource, serial);
        break;
    }
    case Role::none:
        break;
    }
}

void Surface::acknowledge(std::uint32_t serial) {
    const auto found = std::ranges::find(configures, serial);
    if (found == configures.end()) {
        wl_resource_post_error(shell_resource != nullptr ? shell_resource : role_resource, 4,
                               "wrong configure serial: %u", serial);
        return;
    }
    configures.erase(configures.begin(), found + 1);
    acknowledged = true;
    ++acknowledgements;
    acknowledged_size = sizes[serial];
    acknowledged_place = places[serial];
}

void Surface::close() {
    if (role == Role::layer) {
        zwlr_layer_surface_v1_send_closed(role_resource);
    } else if (role == Role::popup) {
        // The newest first.
        while (!popups.empty()) {
            auto *popup = popups.back();
            popup->close();
            std::erase(popups, popup);
        }
        xdg_popup_send_popup_done(role_resource);
    } else if (role == Role::toplevel) {
        xdg_toplevel_send_close(role_resource);
    }
}

void Surface::set_scale(std::uint32_t scale) {
    if (fractional != nullptr) {
        wp_fractional_scale_v1_send_preferred_scale(fractional, scale);
    }
    if (wl_resource_get_version(resource) >= WL_SURFACE_PREFERRED_BUFFER_SCALE_SINCE_VERSION) {
        wl_surface_send_preferred_buffer_scale(resource, static_cast<int>((scale + 119) / 120));
    }
}

void Surface::finish_frame() {
    for (auto *callback : std::exchange(frames, {})) {
        wl_callback_send_done(callback, 0);
        wl_resource_destroy(callback);
    }
}

void Surface::commit() {
    ++commits;
    const auto fault = [this](const std::string &text) { compositor.faults.push_back(text); };
    const bool has_role = role != Role::none;
    if (pending.attached && pending.buffer != nullptr && has_role && !acknowledged) {
        wl_resource_post_error(role_resource, 0, "a buffer before the first configure");
        return;
    }
    if (role == Role::lock) {
        if (!acknowledged) {
            wl_resource_post_error(role_resource, 0, "a commit before the first acknowledgement");
            return;
        }
        if (!(pending.attached && pending.buffer != nullptr) && !mapped) {
            wl_resource_post_error(role_resource, 1, "a commit without a buffer");
            return;
        }
    }

    if (pending.input) {
        input = *std::exchange(pending.input, std::nullopt);
    }
    if (pending.opaque) {
        opaque = *std::exchange(pending.opaque, std::nullopt);
    }
    if (pending.blur) {
        blur = *std::exchange(pending.blur, std::nullopt);
    }
    if (pending.destination) {
        destination = *std::exchange(pending.destination, std::nullopt);
    }
    place = acknowledged_place;
    buffer_scale = pending.buffer_scale;
    frames.insert(frames.end(), pending.frames.begin(), pending.frames.end());
    pending.frames.clear();

    if (role == Role::layer) {
        const auto &wanted = pending.layer;
        const bool wide = (wanted.anchors & 12) == 12, tall = (wanted.anchors & 3) == 3;
        if ((wanted.size.width == 0 && !wide) || (wanted.size.height == 0 && !tall)) {
            wl_resource_post_error(role_resource, 1, "a size of 0 without two anchors");
            return;
        }
        const bool moved = wanted.size != layer.size || wanted.anchors != layer.anchors ||
                           wanted.left != layer.left || wanted.right != layer.right ||
                           wanted.top != layer.top || wanted.bottom != layer.bottom;
        layer = wanted;
        if (!asked || moved) {
            const auto space = output != nullptr ? output->logical() : Size{1920, 1080};
            Size size = layer.size;
            if (size.width == 0) {
                size.width = space.width - layer.left - layer.right;
            }
            if (size.height == 0) {
                size.height = space.height - layer.top - layer.bottom;
            }
            if (!asked || size != configured) {
                asked = true;
                configure(size);
            }
        }
    } else if (role == Role::popup && !asked) {
        asked = true;
        if (parent == nullptr) {
            wl_resource_post_error(shell_resource, 3, "xdg_popup has no parent");
            return;
        }
        if (!parent->mapped) {
            fault("a popup on a window that is not visible");
        }
        configure(positioner.size);
    } else if (role == Role::toplevel && !asked) {
        asked = true;
        configure({0, 0});
    }

    if (std::exchange(pending.attached, false)) {
        auto *next = std::exchange(pending.buffer, nullptr);
        if (next == nullptr) {
            mapped = false;
            content.clear();
            pixels = {};
        } else {
            ++painted;
            auto shown = pixels_of(next);
            damage = std::exchange(pending.damage, {});
            if (damage.empty()) {
                fault("a new buffer without damage");
            }
            if (shown.size != pixels) {
                // The whole picture is new, whatever the client says.
                content = shown.copy;
                pixels = shown.size;
            } else {
                for (const auto &area : damage) {
                    for (int y = std::max(area.y, 0);
                         y < std::min(area.y + area.height, pixels.height); ++y) {
                        for (int x = std::max(area.x, 0);
                             x < std::min(area.x + area.width, pixels.width); ++x) {
                            const auto at = static_cast<std::size_t>(y) *
                                                static_cast<std::size_t>(pixels.width) +
                                            static_cast<std::size_t>(x);
                            content[at] = shown.copy[at];
                        }
                    }
                }
                if (content != shown.copy) {
                    fault("pixels changed outside of the damage");
                }
            }
            if (destination.empty() &&
                (pixels.width % buffer_scale != 0 || pixels.height % buffer_scale != 0)) {
                wl_resource_post_error(resource, 2, "the buffer does not fit its scale");
                return;
            }
            if (role == Role::lock && size() != acknowledged_size) {
                wl_resource_post_error(role_resource, 2, "the wrong size");
                return;
            }
            // The old buffer goes back once this one is there.
            if (auto *old = std::exchange(buffer, next); old != nullptr && old != next) {
                compositor.release_buffer(old);
            } else if (old == next && compositor.release == Compositor::Release::when_replaced) {
                fault("a buffer that is still in use was attached again");
            }
            compositor.hold_buffer(next, std::move(shown.copy));
            if (compositor.release == Compositor::Release::at_once) {
                buffer = nullptr;
                compositor.release_buffer(next);
            }
            if (!mapped) {
                keyboard_when_mapped = layer.keyboard;
            }
            if (!std::exchange(mapped, true) && output != nullptr) {
                for (auto *known : output->resources) {
                    if (wl_resource_get_client(known) == wl_resource_get_client(resource)) {
                        wl_surface_send_enter(resource, known);
                    }
                }
            }
        }
    }
    if (on_commit) {
        on_commit();
    }
    if (!compositor.hold_frames) {
        finish_frame();
    }
}

// Pictures of other programs

// What a client has of a program: an entry of the list, or a source of pictures.
struct Compositor::ProgramObject {
    Compositor &compositor;
    Program *program;             // null after its end
    wl_resource *entry = nullptr; // of a list
};

struct Compositor::Capture {
    Compositor &compositor;
    Program *program; // null after its end
    wl_resource *session;
    wl_resource *frame = nullptr, *buffer = nullptr;
    bool asked = false;
    bool changed = true; // since the last picture

    // Says what kind of buffer is needed.
    void describe() const {
        if (program == nullptr) {
            ext_image_copy_capture_session_v1_send_stopped(session);
            return;
        }
        auto modifiers = compositor.dmabufs.modifiers;
        ext_image_copy_capture_session_v1_send_buffer_size(
            session, static_cast<std::uint32_t>(program->size.width),
            static_cast<std::uint32_t>(program->size.height));
        for (const std::uint32_t format : program->shm_formats) {
            ext_image_copy_capture_session_v1_send_shm_format(session, format);
        }
        if (!modifiers.empty()) {
            wl_array array{.size = modifiers.size() * 8, .alloc = 0, .data = modifiers.data()};
            ext_image_copy_capture_session_v1_send_dmabuf_format(session, program->format, &array);
        }
        ext_image_copy_capture_session_v1_send_done(session);
    }

    // In the format of the buffer. Where alpha means nothing, it is 0.
    void copy_shared(wl_shm_buffer *shared, std::vector<std::uint32_t> row) const {
        const auto format = wl_shm_buffer_get_format(shared);
        if (!std::ranges::contains(program->shm_formats, format)) {
            compositor.faults.emplace_back("a picture in a format that was not offered");
            return;
        }
        const bool swapped = format == WL_SHM_FORMAT_ABGR8888 || format == WL_SHM_FORMAT_XBGR8888;
        const bool opaque = format == WL_SHM_FORMAT_XRGB8888 || format == WL_SHM_FORMAT_XBGR8888;
        for (auto &pixel : row) {
            if (swapped) {
                pixel = (pixel & 0xff00ff00) | (pixel & 0xff) << 16 | (pixel >> 16 & 0xff);
            }
            if (opaque) {
                pixel &= 0xffffff;
            }
        }
        const auto stride = static_cast<std::size_t>(wl_shm_buffer_get_stride(shared));
        wl_shm_buffer_begin_access(shared);
        auto *to = static_cast<std::byte *>(wl_shm_buffer_get_data(shared));
        for (int y = 0; y < program->size.height; ++y) {
            std::memcpy(to + static_cast<std::size_t>(y) * stride, row.data(), row.size() * 4);
        }
        wl_shm_buffer_end_access(shared);
    }

    // Copies the picture once there is something new.
    void go_on() {
        if (!asked || !changed || program == nullptr) {
            return;
        }
        const auto fault = program->fault;
        if (!program->always) {
            program->fault = Program::Fault::none;
        }
        if (fault == Program::Fault::silent) {
            return;
        }
        asked = false;
        if (fault == Program::Fault::stopped) {
            ext_image_copy_capture_session_v1_send_stopped(session);
            return;
        }
        auto *shared = wl_shm_buffer_get(buffer);
        const Size size = shared != nullptr ? Size{wl_shm_buffer_get_width(shared),
                                                   wl_shm_buffer_get_height(shared)}
                                            : data_of<Dmabuf>(buffer)->size;
        if (fault == Program::Fault::unknown) {
            ext_image_copy_capture_frame_v1_send_failed(frame, 0);
            return;
        }
        if (fault == Program::Fault::wrong_buffer || size != program->size) {
            ext_image_copy_capture_frame_v1_send_failed(frame, 1);
            return;
        }
        std::vector<std::uint32_t> row(static_cast<std::size_t>(program->size.width),
                                       program->color);
        if (program->right) {
            std::fill(row.begin() + program->size.width / 2, row.end(), *program->right);
        }
        if (shared != nullptr) {
            copy_shared(shared, std::move(row));
        } else {
            const auto &dmabuf = *data_of<Dmabuf>(buffer);
            for (int y = 0; y < program->size.height; ++y) {
                if (pwrite(dmabuf.file.get(), row.data(), row.size() * 4,
                           static_cast<off_t>(dmabuf.offset +
                                              static_cast<std::size_t>(y) * dmabuf.stride)) < 0) {
                    std::abort();
                }
            }
        }
        changed = false;
        ++program->captures;
        ext_image_copy_capture_frame_v1_send_transform(frame, program->transform);
        ext_image_copy_capture_frame_v1_send_damage(frame, 0, 0, program->size.width,
                                                    program->size.height);
        ext_image_copy_capture_frame_v1_send_presentation_time(frame, 0, 0, 0);
        ext_image_copy_capture_frame_v1_send_ready(frame);
    }
};

// What each protocol does.

struct Compositor::Binder {
    // Regions

    static void create_region(wl_client *client, wl_resource *parent, std::uint32_t id) {
        static const struct wl_region_interface impl{
            .destroy = destroy,
            .add = [](wl_client *, wl_resource *region, int x, int y, int width,
                      int height) { data_of<Region>(region)->push_back({x, y, width, height}); },
            .subtract = [](wl_client *, wl_resource *, int, int, int, int) {},
        };
        auto *region =
            wl_resource_create(client, &wl_region_interface, wl_resource_get_version(parent), id);
        wl_resource_set_implementation(region, &impl, new Region, [](wl_resource *resource) {
            delete data_of<Region>(resource);
        });
    }

    // Surfaces

    static void create_surface(wl_client *client, wl_resource *parent, std::uint32_t id) {
        static const struct wl_surface_interface impl{
            .destroy = destroy,
            .attach =
                [](wl_client *, wl_resource *surface, wl_resource *buffer, int, int) {
                    data_of<Surface>(surface)->pending.attached = true;
                    data_of<Surface>(surface)->pending.buffer = buffer;
                },
            .damage =
                [](wl_client *, wl_resource *surface, int, int, int, int) {
                    data_of<Surface>(surface)->compositor.faults.emplace_back("inexact damage");
                },
            .frame =
                [](wl_client *client, wl_resource *surface, std::uint32_t id) {
                    auto *callback = wl_resource_create(client, &wl_callback_interface, 1, id);
                    wl_resource_set_implementation(
                        callback, nullptr, data_of<Surface>(surface), [](wl_resource *callback) {
                            if (auto *surface = data_of<Surface>(callback)) {
                                forget(surface->frames, callback);
                                forget(surface->pending.frames, callback);
                            }
                        });
                    data_of<Surface>(surface)->pending.frames.push_back(callback);
                },
            .set_opaque_region =
                [](wl_client *, wl_resource *surface, wl_resource *region) {
                    data_of<Surface>(surface)->pending.opaque =
                        region != nullptr ? *data_of<Region>(region) : Region{};
                },
            .set_input_region =
                [](wl_client *, wl_resource *surface, wl_resource *region) {
                    std::optional<Region> areas;
                    if (region != nullptr) {
                        areas = *data_of<Region>(region);
                    }
                    data_of<Surface>(surface)->pending.input = std::move(areas);
                },
            .commit = [](wl_client *,
                         wl_resource *surface) { data_of<Surface>(surface)->commit(); },
            .set_buffer_transform = [](wl_client *, wl_resource *, int) {},
            .set_buffer_scale =
                [](wl_client *, wl_resource *surface, int scale) {
                    data_of<Surface>(surface)->pending.buffer_scale = scale;
                },
            .damage_buffer =
                [](wl_client *, wl_resource *surface, int x, int y, int width, int height) {
                    data_of<Surface>(surface)->pending.damage.push_back({x, y, width, height});
                },
            .offset = [](wl_client *, wl_resource *, int, int) {},
            .get_release = nullptr,
        };
        auto &self = *data_of<Compositor>(parent);
        auto *resource =
            wl_resource_create(client, &wl_surface_interface, wl_resource_get_version(parent), id);
        self.surfaces.push_back(std::make_unique<Surface>(self, resource));
        wl_resource_set_implementation(resource, &impl, self.surfaces.back().get(),
                                       [](wl_resource *resource) {
                                           auto *surface = data_of<Surface>(resource);
                                           surface->compositor.surface_destroyed(*surface);
                                       });
    }

    static void bind_compositor(wl_client *client, void *data, std::uint32_t version,
                                std::uint32_t id) {
        static const struct wl_compositor_interface impl{
            .create_surface = create_surface,
            .create_region = create_region,
            .release = destroy,
        };
        auto *resource =
            wl_resource_create(client, &wl_compositor_interface, static_cast<int>(version), id);
        wl_resource_set_implementation(resource, &impl, data, nullptr);
    }

    // Monitors

    static void bind_output(wl_client *client, void *data, std::uint32_t version,
                            std::uint32_t id) {
        static const struct wl_output_interface impl{.release = destroy};
        auto *output = static_cast<Output *>(data);
        auto *resource =
            wl_resource_create(client, &wl_output_interface, static_cast<int>(version), id);
        wl_resource_set_implementation(resource, &impl, output, [](wl_resource *resource) {
            if (auto *output = data_of<Output>(resource)) {
                forget(output->resources, resource);
            }
        });
        output->resources.push_back(resource);
        output->describe(resource);
    }

    static void bind_output_details(wl_client *client, void *data, std::uint32_t version,
                                    std::uint32_t id) {
        static const struct zxdg_output_v1_interface details_impl{.destroy = destroy};
        static const struct zxdg_output_manager_v1_interface impl{
            .destroy = destroy,
            .get_xdg_output =
                [](wl_client *client, wl_resource *manager, std::uint32_t id, wl_resource *of) {
                    auto *output = data_of<Output>(of);
                    auto *resource = wl_resource_create(client, &zxdg_output_v1_interface,
                                                        wl_resource_get_version(manager), id);
                    wl_resource_set_implementation(
                        resource, &details_impl, output, [](wl_resource *resource) {
                            if (auto *output = data_of<Output>(resource)) {
                                forget(output->details, resource);
                            }
                        });
                    if (output == nullptr) {
                        return;
                    }
                    output->details.push_back(resource);
                    output->describe_details(resource);
                    if (wl_resource_get_version(manager) >= 3 && wl_resource_get_version(of) >= 2) {
                        wl_output_send_done(of);
                    }
                },
        };
        auto *resource = wl_resource_create(client, &zxdg_output_manager_v1_interface,
                                            static_cast<int>(version), id);
        wl_resource_set_implementation(resource, &impl, data, nullptr);
    }

    // Scale

    static void bind_viewporter(wl_client *client, void *data, std::uint32_t version,
                                std::uint32_t id) {
        static const struct wp_viewport_interface viewport_impl{
            .destroy = destroy,
            .set_source = [](wl_client *, wl_resource *, wl_fixed_t, wl_fixed_t, wl_fixed_t,
                             wl_fixed_t) {},
            .set_destination =
                [](wl_client *, wl_resource *resource, int width, int height) {
                    data_of<Surface>(resource)->pending.destination = Size{width, height};
                },
        };
        static const struct wp_viewporter_interface impl{
            .destroy = destroy,
            .get_viewport =
                [](wl_client *client, wl_resource *, std::uint32_t id, wl_resource *surface) {
                    auto *resource = wl_resource_create(client, &wp_viewport_interface, 1, id);
                    data_of<Surface>(surface)->viewport = resource;
                    wl_resource_set_implementation(resource, &viewport_impl,
                                                   data_of<Surface>(surface), nullptr);
                },
        };
        auto *resource =
            wl_resource_create(client, &wp_viewporter_interface, static_cast<int>(version), id);
        wl_resource_set_implementation(resource, &impl, data, nullptr);
    }

    static void bind_fractional_scale(wl_client *client, void *data, std::uint32_t version,
                                      std::uint32_t id) {
        static const struct wp_fractional_scale_v1_interface scale_impl{.destroy = destroy};
        static const struct wp_fractional_scale_manager_v1_interface impl{
            .destroy = destroy,
            .get_fractional_scale =
                [](wl_client *client, wl_resource *, std::uint32_t id, wl_resource *surface) {
                    auto *resource =
                        wl_resource_create(client, &wp_fractional_scale_v1_interface, 1, id);
                    data_of<Surface>(surface)->fractional = resource;
                    wl_resource_set_implementation(resource, &scale_impl, data_of<Surface>(surface),
                                                   [](wl_resource *resource) {
                                                       if (auto *surface =
                                                               data_of<Surface>(resource)) {
                                                           surface->fractional = nullptr;
                                                       }
                                                   });
                },
        };
        auto *resource = wl_resource_create(client, &wp_fractional_scale_manager_v1_interface,
                                            static_cast<int>(version), id);
        wl_resource_set_implementation(resource, &impl, data, nullptr);
    }

    // Gives a surface its role.
    static Surface *take(wl_resource *surface, Surface::Role role, wl_resource *resource) {
        auto *target = data_of<Surface>(surface);
        if (target->role != Surface::Role::none || target->mapped) {
            wl_resource_post_error(resource, 0, "the surface has a role already");
        }
        target->role = role;
        target->role_resource = resource;
        return target;
    }

    static void role_destroyed(wl_resource *resource) {
        if (auto *surface = data_of<Surface>(resource)) {
            surface->role = Surface::Role::none;
            surface->role_resource = nullptr;
            surface->mapped = false;
            if (surface->parent != nullptr) {
                std::erase(surface->parent->popups, surface);
                surface->parent = nullptr;
            }
        }
    }

    // Bars and panels

    static void bind_layer_shell(wl_client *client, void *data, std::uint32_t version,
                                 std::uint32_t id) {
        static const struct zwlr_layer_surface_v1_interface layer_impl{
            .set_size =
                [](wl_client *, wl_resource *resource, std::uint32_t width, std::uint32_t height) {
                    data_of<Surface>(resource)->pending.layer.size = {static_cast<int>(width),
                                                                      static_cast<int>(height)};
                },
            .set_anchor =
                [](wl_client *, wl_resource *resource, std::uint32_t anchors) {
                    data_of<Surface>(resource)->pending.layer.anchors = anchors;
                },
            .set_exclusive_zone =
                [](wl_client *, wl_resource *resource, int zone) {
                    data_of<Surface>(resource)->pending.layer.zone = zone;
                },
            .set_margin =
                [](wl_client *, wl_resource *resource, int top, int right, int bottom, int left) {
                    auto &layer = data_of<Surface>(resource)->pending.layer;
                    layer.top = top;
                    layer.right = right;
                    layer.bottom = bottom;
                    layer.left = left;
                },
            .set_keyboard_interactivity =
                [](wl_client *, wl_resource *resource, std::uint32_t mode) {
                    if (mode > (wl_resource_get_version(resource) >= 4 ? 2U : 1U)) {
                        wl_resource_post_error(resource, 3, "unknown keyboard mode");
                    }
                    data_of<Surface>(resource)->pending.layer.keyboard = mode;
                },
            .get_popup =
                [](wl_client *, wl_resource *resource, wl_resource *popup) {
                    auto *child = data_of<Surface>(popup);
                    child->parent = data_of<Surface>(resource);
                    child->parent->popups.push_back(child);
                },
            .ack_configure =
                [](wl_client *, wl_resource *resource, std::uint32_t serial) {
                    data_of<Surface>(resource)->acknowledge(serial);
                },
            .destroy = destroy,
            .set_layer =
                [](wl_client *, wl_resource *resource, std::uint32_t layer) {
                    data_of<Surface>(resource)->pending.layer.layer = layer;
                },
            .set_exclusive_edge = [](wl_client *, wl_resource *, std::uint32_t) {},
        };
        static const struct zwlr_layer_shell_v1_interface impl{
            .get_layer_surface =
                [](wl_client *client, wl_resource *shell, std::uint32_t id, wl_resource *surface,
                   wl_resource *output, std::uint32_t layer, const char *name) {
                    auto *resource = wl_resource_create(client, &zwlr_layer_surface_v1_interface,
                                                        wl_resource_get_version(shell), id);
                    auto *target = take(surface, Surface::Role::layer, resource);
                    target->pending.layer.layer = layer;
                    target->pending.layer.name = name;
                    wl_resource_set_implementation(resource, &layer_impl, target, role_destroyed);
                    target->output = output != nullptr ? data_of<Output>(output)
                                                       : target->compositor.first_output();
                    if (target->output == nullptr) {
                        zwlr_layer_surface_v1_send_closed(resource);
                        return;
                    }
                    target->set_scale(target->output->scale);
                },
            .destroy = destroy,
        };
        auto *resource = wl_resource_create(client, &zwlr_layer_shell_v1_interface,
                                            static_cast<int>(version), id);
        wl_resource_set_implementation(resource, &impl, data, nullptr);
    }

    // Popups and normal windows

    static void create_positioner(wl_client *client, wl_resource *shell, std::uint32_t id) {
        static const struct xdg_positioner_interface impl{
            .destroy = destroy,
            .set_size =
                [](wl_client *, wl_resource *resource, int width, int height) {
                    if (width <= 0 || height <= 0) {
                        wl_resource_post_error(resource, 0, "an empty popup");
                    }
                    data_of<Positioner>(resource)->size = {width, height};
                },
            .set_anchor_rect =
                [](wl_client *, wl_resource *resource, int x, int y, int width, int height) {
                    if (width <= 0 || height <= 0) {
                        wl_resource_post_error(resource, 0, "an empty anchor");
                    }
                    data_of<Positioner>(resource)->anchor_rect = {x, y, width, height};
                },
            .set_anchor =
                [](wl_client *, wl_resource *resource, std::uint32_t anchor) {
                    data_of<Positioner>(resource)->anchor = anchor;
                },
            .set_gravity =
                [](wl_client *, wl_resource *resource, std::uint32_t gravity) {
                    data_of<Positioner>(resource)->gravity = gravity;
                },
            .set_constraint_adjustment =
                [](wl_client *, wl_resource *resource, std::uint32_t adjustment) {
                    data_of<Positioner>(resource)->adjustment = adjustment;
                },
            .set_offset =
                [](wl_client *, wl_resource *resource, int x, int y) {
                    data_of<Positioner>(resource)->offset_x = x;
                    data_of<Positioner>(resource)->offset_y = y;
                },
            .set_reactive =
                [](wl_client *, wl_resource *resource) {
                    data_of<Positioner>(resource)->reactive = true;
                },
            .set_parent_size = [](wl_client *, wl_resource *, int, int) {},
            .set_parent_configure = [](wl_client *, wl_resource *, std::uint32_t) {},
        };
        auto *resource = wl_resource_create(client, &xdg_positioner_interface,
                                            wl_resource_get_version(shell), id);
        wl_resource_set_implementation(resource, &impl, new Positioner, [](wl_resource *resource) {
            delete data_of<Positioner>(resource);
        });
    }

    static void get_popup(wl_client *client, wl_resource *shell_surface, std::uint32_t id,
                          wl_resource *parent, wl_resource *positioner) {
        static const struct xdg_popup_interface impl{
            .destroy =
                [](wl_client *, wl_resource *resource) {
                    auto *surface = data_of<Surface>(resource);
                    if (surface != nullptr && !surface->popups.empty()) {
                        wl_resource_post_error(surface->compositor.shell, 2,
                                               "not the newest popup");
                        return;
                    }
                    wl_resource_destroy(resource);
                },
            .grab =
                [](wl_client *, wl_resource *resource, wl_resource *, std::uint32_t serial) {
                    auto *surface = data_of<Surface>(resource);
                    if (surface->mapped) {
                        wl_resource_post_error(resource, 0, "a grab after it was visible");
                    }
                    surface->grab = serial;
                },
            .reposition =
                [](wl_client *, wl_resource *resource, wl_resource *positioner,
                   std::uint32_t token) {
                    auto *surface = data_of<Surface>(resource);
                    surface->positioner = *data_of<Positioner>(positioner);
                    xdg_popup_send_repositioned(resource, token);
                    surface->configure(surface->positioner.size);
                },
        };
        auto *resource = wl_resource_create(client, &xdg_popup_interface,
                                            wl_resource_get_version(shell_surface), id);
        auto *surface = data_of<Surface>(shell_surface);
        take(surface->resource, Surface::Role::popup, resource);
        surface->positioner = *data_of<Positioner>(positioner);
        if (parent != nullptr) {
            surface->parent = data_of<Surface>(parent);
            surface->parent->popups.push_back(surface);
        }
        wl_resource_set_implementation(resource, &impl, surface, role_destroyed);
        if (auto *output = surface->compositor.first_output()) {
            surface->set_scale(output->scale);
        }
    }

    static void get_toplevel(wl_client *client, wl_resource *shell_surface, std::uint32_t id) {
        static const struct xdg_toplevel_interface impl{
            .destroy = destroy,
            .set_parent = [](wl_client *, wl_resource *, wl_resource *) {},
            .set_title = [](wl_client *, wl_resource *resource,
                            const char *title) { data_of<Surface>(resource)->title = title; },
            .set_app_id = [](wl_client *, wl_resource *resource,
                             const char *app_id) { data_of<Surface>(resource)->app_id = app_id; },
            .show_window_menu = [](wl_client *, wl_resource *, wl_resource *, std::uint32_t, int,
                                   int) {},
            .move = [](wl_client *, wl_resource *, wl_resource *, std::uint32_t) {},
            .resize = [](wl_client *, wl_resource *, wl_resource *, std::uint32_t,
                         std::uint32_t) {},
            .set_max_size = [](wl_client *, wl_resource *, int, int) {},
            .set_min_size = [](wl_client *, wl_resource *, int, int) {},
            .set_maximized = [](wl_client *, wl_resource *) {},
            .unset_maximized = [](wl_client *, wl_resource *) {},
            .set_fullscreen = [](wl_client *, wl_resource *, wl_resource *) {},
            .unset_fullscreen = [](wl_client *, wl_resource *) {},
            .set_minimized = [](wl_client *, wl_resource *) {},
        };
        auto *resource = wl_resource_create(client, &xdg_toplevel_interface,
                                            wl_resource_get_version(shell_surface), id);
        auto *surface = data_of<Surface>(shell_surface);
        take(surface->resource, Surface::Role::toplevel, resource);
        wl_resource_set_implementation(resource, &impl, surface, role_destroyed);
    }

    static void bind_xdg_shell(wl_client *client, void *data, std::uint32_t version,
                               std::uint32_t id) {
        static const struct xdg_surface_interface surface_impl{
            .destroy =
                [](wl_client *, wl_resource *resource) {
                    if (auto *surface = data_of<Surface>(resource);
                        surface != nullptr && surface->role != Surface::Role::none) {
                        wl_resource_post_error(resource, 6, "it still has a role");
                        return;
                    }
                    wl_resource_destroy(resource);
                },
            .get_toplevel = get_toplevel,
            .get_popup = get_popup,
            .set_window_geometry =
                [](wl_client *, wl_resource *resource, int x, int y, int width, int height) {
                    data_of<Surface>(resource)->geometry = {x, y, width, height};
                },
            .ack_configure =
                [](wl_client *, wl_resource *resource, std::uint32_t serial) {
                    data_of<Surface>(resource)->acknowledge(serial);
                },
        };
        static const struct xdg_wm_base_interface impl{
            .destroy = destroy,
            .create_positioner = create_positioner,
            .get_xdg_surface =
                [](wl_client *client, wl_resource *shell, std::uint32_t id, wl_resource *surface) {
                    auto *resource = wl_resource_create(client, &xdg_surface_interface,
                                                        wl_resource_get_version(shell), id);
                    data_of<Surface>(surface)->shell_resource = resource;
                    wl_resource_set_implementation(
                        resource, &surface_impl, data_of<Surface>(surface),
                        [](wl_resource *resource) {
                            if (auto *surface = data_of<Surface>(resource)) {
                                surface->shell_resource = nullptr;
                            }
                        });
                },
            .pong = [](wl_client *, wl_resource *shell,
                       std::uint32_t) { ++data_of<Compositor>(shell)->pongs; },
        };
        auto *resource =
            wl_resource_create(client, &xdg_wm_base_interface, static_cast<int>(version), id);
        static_cast<Compositor *>(data)->shell = resource;
        wl_resource_set_implementation(resource, &impl, data, [](wl_resource *resource) {
            auto *self = data_of<Compositor>(resource);
            if (self->shell == resource) {
                self->shell = nullptr;
            }
        });
    }

    static void bind_decoration(wl_client *client, void *data, std::uint32_t version,
                                std::uint32_t id) {
        static const struct zxdg_toplevel_decoration_v1_interface decoration_impl{
            .destroy =
                [](wl_client *, wl_resource *resource) {
                    if (auto *surface = data_of<Surface>(resource);
                        surface != nullptr && surface->role == Surface::Role::none) {
                        surface->compositor.faults.emplace_back(
                            "the window went before its title bar");
                    }
                    wl_resource_destroy(resource);
                },
            .set_mode =
                [](wl_client *, wl_resource *resource, std::uint32_t mode) {
                    data_of<Surface>(resource)->server_decoration =
                        mode == ZXDG_TOPLEVEL_DECORATION_V1_MODE_SERVER_SIDE;
                },
            .unset_mode = [](wl_client *, wl_resource *) {},
        };
        static const struct zxdg_decoration_manager_v1_interface impl{
            .destroy = destroy,
            .get_toplevel_decoration =
                [](wl_client *client, wl_resource *, std::uint32_t id, wl_resource *toplevel) {
                    auto *resource =
                        wl_resource_create(client, &zxdg_toplevel_decoration_v1_interface, 1, id);
                    wl_resource_set_implementation(resource, &decoration_impl,
                                                   data_of<Surface>(toplevel), nullptr);
                },
        };
        auto *resource = wl_resource_create(client, &zxdg_decoration_manager_v1_interface,
                                            static_cast<int>(version), id);
        wl_resource_set_implementation(resource, &impl, data, nullptr);
    }

    static void bind_single_pixel(wl_client *client, void *data, std::uint32_t version,
                                  std::uint32_t id) {
        static const struct wp_single_pixel_buffer_manager_v1_interface impl{
            .destroy = destroy,
            .create_u32_rgba_buffer =
                [](wl_client *client, wl_resource *manager, std::uint32_t id, std::uint32_t red,
                   std::uint32_t green, std::uint32_t blue, std::uint32_t alpha) {
                    auto *resource = wl_resource_create(client, &wl_buffer_interface, 1, id);
                    const auto top = [](std::uint32_t channel) { return channel >> 24; };
                    ++data_of<Compositor>(manager)->buffers;
                    wl_resource_set_implementation(
                        resource, &solid_buffer_impl,
                        new SolidBuffer(top(alpha) << 24 | top(red) << 16 | top(green) << 8 |
                                        top(blue)),
                        [](wl_resource *resource) { delete data_of<SolidBuffer>(resource); });
                },
        };
        auto *resource = wl_resource_create(client, &wp_single_pixel_buffer_manager_v1_interface,
                                            static_cast<int>(version), id);
        wl_resource_set_implementation(resource, &impl, data, nullptr);
    }

    static wl_resource *program_object(Compositor &compositor, wl_client *client,
                                       const wl_interface &interface, std::uint32_t id,
                                       const void *impl, Program *program) {
        auto &object = *compositor.program_objects_.emplace_back(
            std::make_unique<ProgramObject>(compositor, program));
        auto *resource = wl_resource_create(client, &interface, 1, id);
        wl_resource_set_implementation(resource, impl, &object, [](wl_resource *resource) {
            auto *object = data_of<ProgramObject>(resource);
            std::erase_if(object->compositor.program_objects_,
                          [&](const auto &item) { return item.get() == object; });
        });
        return resource;
    }

    static void list_program(Compositor &self, wl_resource *list, Program &program) {
        static const struct ext_foreign_toplevel_handle_v1_interface impl{.destroy = destroy};
        auto *handle = program_object(self, wl_resource_get_client(list),
                                      ext_foreign_toplevel_handle_v1_interface, 0, &impl, &program);
        data_of<ProgramObject>(handle)->entry = handle;
        ext_foreign_toplevel_list_v1_send_toplevel(list, handle);
        ext_foreign_toplevel_handle_v1_send_identifier(handle, program.identifier.c_str());
        ext_foreign_toplevel_handle_v1_send_done(handle);
    }

    static void bind_program_list(wl_client *client, void *data, std::uint32_t, std::uint32_t id) {
        static const struct ext_foreign_toplevel_list_v1_interface impl{
            .stop =
                [](wl_client *, wl_resource *resource) {
                    std::erase(data_of<Compositor>(resource)->program_lists_, resource);
                    ext_foreign_toplevel_list_v1_send_finished(resource);
                },
            .destroy = destroy,
        };
        auto &self = *static_cast<Compositor *>(data);
        auto *list = wl_resource_create(client, &ext_foreign_toplevel_list_v1_interface, 1, id);
        wl_resource_set_implementation(list, &impl, data, [](wl_resource *resource) {
            std::erase(data_of<Compositor>(resource)->program_lists_, resource);
        });
        self.program_lists_.push_back(list);
        for (const auto &program : self.programs) {
            list_program(self, list, *program);
        }
    }

    static void bind_program_source(wl_client *client, void *data, std::uint32_t,
                                    std::uint32_t id) {
        static const struct ext_image_capture_source_v1_interface source_impl{.destroy = destroy};
        static const struct ext_foreign_toplevel_image_capture_source_manager_v1_interface impl{
            .create_source =
                [](wl_client *client, wl_resource *manager, std::uint32_t id,
                   wl_resource *toplevel) {
                    program_object(*data_of<Compositor>(manager), client,
                                   ext_image_capture_source_v1_interface, id, &source_impl,
                                   data_of<ProgramObject>(toplevel)->program);
                },
            .destroy = destroy,
        };
        auto *resource = wl_resource_create(
            client, &ext_foreign_toplevel_image_capture_source_manager_v1_interface, 1, id);
        wl_resource_set_implementation(resource, &impl, data, nullptr);
    }

    static void bind_capture(wl_client *client, void *data, std::uint32_t, std::uint32_t id) {
        static const struct ext_image_copy_capture_frame_v1_interface frame_impl{
            .destroy = destroy,
            .attach_buffer =
                [](wl_client *, wl_resource *resource, wl_resource *buffer) {
                    data_of<Capture>(resource)->buffer = buffer;
                },
            .damage_buffer = [](wl_client *, wl_resource *, int, int, int, int) {},
            .capture =
                [](wl_client *, wl_resource *resource) {
                    auto *capture = data_of<Capture>(resource);
                    if (capture->buffer == nullptr || capture->asked) {
                        wl_resource_post_error(resource, 1, "a capture without a buffer");
                        return;
                    }
                    capture->asked = true;
                    if (capture->program != nullptr) {
                        ++capture->program->asked;
                    }
                    capture->go_on();
                },
        };
        static const struct ext_image_copy_capture_session_v1_interface session_impl{
            .create_frame =
                [](wl_client *client, wl_resource *resource, std::uint32_t id) {
                    auto *capture = data_of<Capture>(resource);
                    if (capture->frame != nullptr) {
                        wl_resource_post_error(resource, 1, "a second frame");
                        return;
                    }
                    capture->frame = wl_resource_create(
                        client, &ext_image_copy_capture_frame_v1_interface, 1, id);
                    wl_resource_set_implementation(
                        capture->frame, &frame_impl, capture, [](wl_resource *resource) {
                            if (auto *capture = data_of<Capture>(resource)) {
                                capture->frame = capture->buffer = nullptr;
                                capture->asked = false;
                            }
                        });
                },
            .destroy = destroy,
        };
        static const struct ext_image_copy_capture_manager_v1_interface impl{
            .create_session =
                [](wl_client *client, wl_resource *manager, std::uint32_t id, wl_resource *source,
                   std::uint32_t) {
                    auto &self = *data_of<Compositor>(manager);
                    auto *resource = wl_resource_create(
                        client, &ext_image_copy_capture_session_v1_interface, 1, id);
                    auto &capture = *self.captures_.emplace_back(std::make_unique<Capture>(
                        self, data_of<ProgramObject>(source)->program, resource));
                    wl_resource_set_implementation(
                        resource, &session_impl, &capture, [](wl_resource *resource) {
                            auto *capture = data_of<Capture>(resource);
                            if (capture->frame != nullptr) {
                                wl_resource_set_user_data(capture->frame, nullptr);
                            }
                            std::erase_if(capture->compositor.captures_,
                                          [&](const auto &item) { return item.get() == capture; });
                        });
                    capture.describe();
                },
            .create_pointer_cursor_session = nullptr,
            .destroy = destroy,
        };
        auto *resource =
            wl_resource_create(client, &ext_image_copy_capture_manager_v1_interface, 1, id);
        wl_resource_set_implementation(resource, &impl, data, nullptr);
    }

    static void send_feedback(const Compositor &compositor, wl_resource *feedback) {
        struct Format {
            std::uint32_t format, unused;
            std::uint64_t modifier;
        };
        // Something else comes first, so that the numbers of the entries matter.
        std::vector<Format> table{{argb8888 + 7, 0, 77}};
        std::vector<std::uint16_t> indices{0};
        for (const auto modifier : compositor.dmabufs.modifiers) {
            indices.push_back(static_cast<std::uint16_t>(table.size()));
            table.push_back({argb8888, 0, modifier});
        }
        const Fd file(memfd_create("formats", MFD_CLOEXEC));
        const auto bytes = table.size() * sizeof(Format);
        if (write(file.get(), table.data(), bytes) != static_cast<ssize_t>(bytes)) {
            std::abort();
        }
        zwp_linux_dmabuf_feedback_v1_send_format_table(
            feedback, file.get(), static_cast<std::uint32_t>(bytes) + compositor.dmabufs.missing);
        auto number = compositor.dmabufs.device;
        wl_array device{.size = sizeof number, .alloc = 0, .data = &number};
        zwp_linux_dmabuf_feedback_v1_send_main_device(feedback, &device);
        zwp_linux_dmabuf_feedback_v1_send_tranche_target_device(feedback, &device);
        wl_array formats{.size = indices.size() * 2, .alloc = 0, .data = indices.data()};
        zwp_linux_dmabuf_feedback_v1_send_tranche_flags(feedback, 0);
        zwp_linux_dmabuf_feedback_v1_send_tranche_formats(feedback, &formats);
        zwp_linux_dmabuf_feedback_v1_send_tranche_done(feedback);
        zwp_linux_dmabuf_feedback_v1_send_done(feedback);
    }

    static void bind_dmabuf(wl_client *client, void *data, std::uint32_t version,
                            std::uint32_t id) {
        static const struct zwp_linux_dmabuf_feedback_v1_interface feedback_impl{.destroy =
                                                                                     destroy};
        // Newer versions have more requests, which nobody uses.
        static const auto params_impl = [] {
            struct zwp_linux_buffer_params_v1_interface impl{};
            impl.destroy = destroy;
            impl.add = [](wl_client *, wl_resource *resource, int file, std::uint32_t plane,
                          std::uint32_t offset, std::uint32_t stride, std::uint32_t high,
                          std::uint32_t low) {
                auto *dmabuf = data_of<Dmabuf>(resource);
                dmabuf->file.reset(file);
                dmabuf->offset = offset;
                dmabuf->stride = stride;
                dmabuf->modifier = std::uint64_t{high} << 32 | low;
                if (plane != 0) {
                    wl_resource_post_error(resource, 1, "too many planes");
                }
            };
            impl.create = [](wl_client *client, wl_resource *resource, int width, int height,
                             std::uint32_t format, std::uint32_t) {
                auto *dmabuf = data_of<Dmabuf>(resource);
                auto &dmabufs = dmabuf->compositor.dmabufs;
                dmabuf->size = {width, height};
                if (dmabufs.stall) {
                    return;
                }
                if (dmabufs.refuse || (format != argb8888 && format != xrgb8888) ||
                    !std::ranges::contains(dmabufs.modifiers, dmabuf->modifier)) {
                    zwp_linux_buffer_params_v1_send_failed(resource);
                    return;
                }
                auto *buffer = wl_resource_create(client, &wl_buffer_interface, 1, 0);
                ++dmabufs.accepted;
                ++dmabufs.alive;
                wl_resource_set_implementation(
                    buffer, &dmabuf_impl, new Dmabuf(std::move(*dmabuf)),
                    [](wl_resource *resource) {
                        --data_of<Dmabuf>(resource)->compositor.dmabufs.alive;
                        delete data_of<Dmabuf>(resource);
                    });
                zwp_linux_buffer_params_v1_send_created(resource, buffer);
            };
            impl.create_immed = [](wl_client *, wl_resource *resource, std::uint32_t, int, int,
                                   std::uint32_t, std::uint32_t) {
                wl_resource_post_error(resource, 7, "this may end the connection");
            };
            return impl;
        }();
        static const struct zwp_linux_dmabuf_v1_interface impl{
            .destroy = destroy,
            .create_params =
                [](wl_client *client, wl_resource *manager, std::uint32_t id) {
                    auto *resource =
                        wl_resource_create(client, &zwp_linux_buffer_params_v1_interface,
                                           wl_resource_get_version(manager), id);
                    wl_resource_set_implementation(
                        resource, &params_impl, new Dmabuf{*data_of<Compositor>(manager)},
                        [](wl_resource *resource) { delete data_of<Dmabuf>(resource); });
                },
            .get_default_feedback =
                [](wl_client *client, wl_resource *manager, std::uint32_t id) {
                    auto *resource =
                        wl_resource_create(client, &zwp_linux_dmabuf_feedback_v1_interface,
                                           wl_resource_get_version(manager), id);
                    wl_resource_set_implementation(resource, &feedback_impl, nullptr, nullptr);
                    send_feedback(*data_of<Compositor>(manager), resource);
                },
            .get_surface_feedback = nullptr,
        };
        auto *resource = wl_resource_create(client, &zwp_linux_dmabuf_v1_interface,
                                            static_cast<int>(version), id);
        wl_resource_set_implementation(resource, &impl, data, nullptr);
    }

    static void bind_background_effect(wl_client *client, void *data, std::uint32_t version,
                                       std::uint32_t id) {
        static const struct ext_background_effect_surface_v1_interface effect_impl{
            .destroy = destroy,
            .set_blur_region =
                [](wl_client *, wl_resource *resource, wl_resource *region) {
                    data_of<Surface>(resource)->pending.blur =
                        region != nullptr ? *data_of<Region>(region) : Region{};
                },
        };
        static const struct ext_background_effect_manager_v1_interface impl{
            .destroy = destroy,
            .get_background_effect =
                [](wl_client *client, wl_resource *manager, std::uint32_t id,
                   wl_resource *surface) {
                    auto *target = data_of<Surface>(surface);
                    if (target->effect != nullptr) {
                        wl_resource_post_error(manager, 0, "a second effect");
                    }
                    target->effect = wl_resource_create(
                        client, &ext_background_effect_surface_v1_interface, 1, id);
                    wl_resource_set_implementation(target->effect, &effect_impl, target, nullptr);
                },
        };
        auto *self = static_cast<Compositor *>(data);
        auto *resource = wl_resource_create(client, &ext_background_effect_manager_v1_interface,
                                            static_cast<int>(version), id);
        wl_resource_set_implementation(resource, &impl, data, [](wl_resource *resource) {
            forget(data_of<Compositor>(resource)->effects_, resource);
        });
        self->effects_.push_back(resource);
        ext_background_effect_manager_v1_send_capabilities(resource, self->blur_ ? 1 : 0);
    }

    // Input

    static void bind_seat(wl_client *client, void *data, std::uint32_t version, std::uint32_t id) {
        static const struct wl_pointer_interface pointer_impl{
            .set_cursor =
                [](wl_client *, wl_resource *resource, std::uint32_t serial, wl_resource *surface,
                   int x, int y) {
                    if (auto *seat = data_of<Seat>(resource)) {
                        seat->shape_serial = serial;
                        seat->cursor = surface != nullptr ? data_of<Surface>(surface) : nullptr;
                        seat->cursor_hidden = surface == nullptr;
                        seat->cursor_x = x;
                        seat->cursor_y = y;
                    }
                },
            .release = destroy,
        };
        static const struct wl_keyboard_interface keyboard_impl{.release = destroy};
        static const struct wl_touch_interface touch_impl{.release = destroy};
        static const struct wl_seat_interface impl{
            .get_pointer =
                [](wl_client *client, wl_resource *seat, std::uint32_t id) {
                    add(client, seat, id, wl_pointer_interface, &pointer_impl, &Seat::pointers);
                },
            .get_keyboard =
                [](wl_client *client, wl_resource *resource, std::uint32_t id) {
                    auto *keyboard = add(client, resource, id, wl_keyboard_interface,
                                         &keyboard_impl, &Seat::keyboards);
                    if (auto *seat = data_of<Seat>(resource)) {
                        send_keymap(*seat, keyboard);
                    }
                },
            .get_touch =
                [](wl_client *client, wl_resource *seat, std::uint32_t id) {
                    add(client, seat, id, wl_touch_interface, &touch_impl, &Seat::touches);
                },
            .release = destroy,
        };
        auto *seat = static_cast<Seat *>(data);
        auto *resource =
            wl_resource_create(client, &wl_seat_interface, static_cast<int>(version), id);
        wl_resource_set_implementation(resource, &impl, seat, [](wl_resource *resource) {
            if (auto *seat = data_of<Seat>(resource)) {
                forget(seat->resources, resource);
            }
        });
        seat->resources.push_back(resource);
        wl_seat_send_capabilities(resource, seat->capabilities);
        if (version >= WL_SEAT_NAME_SINCE_VERSION) {
            wl_seat_send_name(resource, "seat");
        }
    }

    // A part of a seat, which is in one of its lists for as long as it exists.
    template <std::vector<wl_resource *> Seat::*list>
    static wl_resource *add_to(wl_client *client, wl_resource *parent, wl_resource *of,
                               std::uint32_t id, const wl_interface &interface, const void *impl) {
        auto *seat = data_of<Seat>(of);
        auto *resource = wl_resource_create(
            client, &interface, std::min(wl_resource_get_version(parent), interface.version), id);
        wl_resource_set_implementation(resource, impl, seat, [](wl_resource *resource) {
            if (auto *seat = data_of<Seat>(resource)) {
                forget(seat->*list, resource);
            }
        });
        if (seat != nullptr) {
            (seat->*list).push_back(resource);
        }
        return resource;
    }
    static wl_resource *add(wl_client *client, wl_resource *seat, std::uint32_t id,
                            const wl_interface &interface, const void *impl,
                            std::vector<wl_resource *> Seat::*list) {
        if (list == &Seat::pointers) {
            return add_to<&Seat::pointers>(client, seat, seat, id, interface, impl);
        }
        if (list == &Seat::keyboards) {
            return add_to<&Seat::keyboards>(client, seat, seat, id, interface, impl);
        }
        return add_to<&Seat::touches>(client, seat, seat, id, interface, impl);
    }

    static void send_keymap(const Seat &seat, wl_resource *keyboard) {
        const Fd fd(memfd_create("keymap", MFD_CLOEXEC));
        const auto size = seat.keymap.size() + 1;
        if (write(fd.get(), seat.keymap.c_str(), size) != static_cast<ssize_t>(size)) {
            std::abort();
        }
        wl_keyboard_send_keymap(keyboard, WL_KEYBOARD_KEYMAP_FORMAT_XKB_V1, fd.get(),
                                static_cast<std::uint32_t>(size));
        if (wl_resource_get_version(keyboard) >= WL_KEYBOARD_REPEAT_INFO_SINCE_VERSION) {
            wl_keyboard_send_repeat_info(keyboard, seat.repeat_rate, seat.repeat_delay);
        }
    }

    static void bind_cursor_shape(wl_client *client, void *data, std::uint32_t version,
                                  std::uint32_t id) {
        static const struct wp_cursor_shape_device_v1_interface device_impl{
            .destroy = destroy,
            .set_shape =
                [](wl_client *, wl_resource *resource, std::uint32_t serial, std::uint32_t shape) {
                    if (shape == 0 || shape > 34) {
                        wl_resource_post_error(resource, 1, "unknown shape");
                    }
                    if (auto *seat = data_of<Seat>(resource)) {
                        seat->shape = shape;
                        seat->shape_serial = serial;
                        seat->cursor_hidden = false;
                    }
                },
        };
        static const struct wp_cursor_shape_manager_v1_interface impl{
            .destroy = destroy,
            .get_pointer =
                [](wl_client *client, wl_resource *manager, std::uint32_t id,
                   wl_resource *pointer) {
                    add_to<&Seat::shapes>(client, manager, pointer, id,
                                          wp_cursor_shape_device_v1_interface, &device_impl);
                },
            .get_tablet_tool_v2 = [](wl_client *, wl_resource *, std::uint32_t, wl_resource *) {},
        };
        auto *resource = wl_resource_create(client, &wp_cursor_shape_manager_v1_interface,
                                            static_cast<int>(version), id);
        wl_resource_set_implementation(resource, &impl, data, nullptr);
    }

    static void bind_text_input(wl_client *client, void *data, std::uint32_t version,
                                std::uint32_t id) {
        static const struct zwp_text_input_v3_interface input_impl{
            .destroy = destroy,
            .enable =
                [](wl_client *, wl_resource *resource) {
                    auto *seat = data_of<Seat>(resource);
                    seat->text = {.enabled = true, .commits = seat->text.commits};
                    seat->text_requests.emplace_back("enable");
                },
            .disable =
                [](wl_client *, wl_resource *resource) {
                    data_of<Seat>(resource)->text.enabled = false;
                    data_of<Seat>(resource)->text_requests.emplace_back("disable");
                },
            .set_surrounding_text =
                [](wl_client *, wl_resource *resource, const char *text, int cursor, int anchor) {
                    auto &state = data_of<Seat>(resource)->text;
                    state.surrounding = text;
                    state.cursor = cursor;
                    state.anchor = anchor;
                },
            .set_text_change_cause =
                [](wl_client *, wl_resource *resource, std::uint32_t cause) {
                    data_of<Seat>(resource)->text.cause = cause;
                },
            .set_content_type =
                [](wl_client *, wl_resource *resource, std::uint32_t hint, std::uint32_t purpose) {
                    data_of<Seat>(resource)->text.hint = hint;
                    data_of<Seat>(resource)->text.purpose = purpose;
                },
            .set_cursor_rectangle =
                [](wl_client *, wl_resource *resource, int x, int y, int width, int height) {
                    data_of<Seat>(resource)->text.area = {x, y, width, height};
                },
            .commit =
                [](wl_client *, wl_resource *resource) {
                    ++data_of<Seat>(resource)->text.commits;
                    data_of<Seat>(resource)->text_requests.emplace_back("commit");
                },
            .set_available_actions = [](wl_client *, wl_resource *, wl_array *) {},
            .show_input_panel = [](wl_client *, wl_resource *) {},
            .hide_input_panel = [](wl_client *, wl_resource *) {},
        };
        static const struct zwp_text_input_manager_v3_interface impl{
            .destroy = destroy,
            .get_text_input =
                [](wl_client *client, wl_resource *manager, std::uint32_t id, wl_resource *seat) {
                    data_of<Seat>(seat)->text.commits = 0;
                    add_to<&Seat::text_inputs>(client, manager, seat, id,
                                               zwp_text_input_v3_interface, &input_impl);
                },
        };
        auto *resource = wl_resource_create(client, &zwp_text_input_manager_v3_interface,
                                            static_cast<int>(version), id);
        wl_resource_set_implementation(resource, &impl, data, nullptr);
    }

    // Activation, idle and lock

    static void bind_activation(wl_client *client, void *data, std::uint32_t version,
                                std::uint32_t id) {
        struct Request {
            Compositor &compositor;
            std::string text;
        };
        static const struct xdg_activation_token_v1_interface token_impl{
            .set_serial =
                [](wl_client *, wl_resource *resource, std::uint32_t serial, wl_resource *) {
                    data_of<Request>(resource)->text += "serial " + std::to_string(serial) + " ";
                },
            .set_app_id =
                [](wl_client *, wl_resource *resource, const char *app_id) {
                    data_of<Request>(resource)->text += "app " + std::string(app_id) + " ";
                },
            .set_surface = [](wl_client *, wl_resource *resource,
                              wl_resource *) { data_of<Request>(resource)->text += "surface "; },
            .commit =
                [](wl_client *, wl_resource *resource) {
                    auto &self = data_of<Request>(resource)->compositor;
                    self.token_requests.push_back(data_of<Request>(resource)->text);
                    xdg_activation_token_v1_send_done(resource, self.token.c_str());
                },
            .destroy = destroy,
        };
        static const struct xdg_activation_v1_interface impl{
            .destroy = destroy,
            .get_activation_token =
                [](wl_client *client, wl_resource *manager, std::uint32_t id) {
                    auto *resource =
                        wl_resource_create(client, &xdg_activation_token_v1_interface, 1, id);
                    wl_resource_set_implementation(
                        resource, &token_impl, new Request(*data_of<Compositor>(manager), {}),
                        [](wl_resource *resource) { delete data_of<Request>(resource); });
                },
            .activate =
                [](wl_client *, wl_resource *manager, const char *token, wl_resource *) {
                    data_of<Compositor>(manager)->activations.emplace_back(token);
                },
        };
        auto *resource =
            wl_resource_create(client, &xdg_activation_v1_interface, static_cast<int>(version), id);
        wl_resource_set_implementation(resource, &impl, data, nullptr);
    }

    static void add_idle(wl_client *client, wl_resource *manager, std::uint32_t id,
                         std::uint32_t timeout, bool input_only) {
        static const struct ext_idle_notification_v1_interface impl{.destroy = destroy};
        auto *self = data_of<Compositor>(manager);
        auto *resource = wl_resource_create(client, &ext_idle_notification_v1_interface,
                                            wl_resource_get_version(manager), id);
        self->idles.push_back(std::make_unique<Idle>(resource, timeout, input_only));
        wl_resource_set_implementation(resource, &impl, self, [](wl_resource *resource) {
            std::erase_if(data_of<Compositor>(resource)->idles,
                          [&](const auto &idle) { return idle->resource == resource; });
        });
    }

    static void bind_idle(wl_client *client, void *data, std::uint32_t version, std::uint32_t id) {
        static const struct ext_idle_notifier_v1_interface impl{
            .destroy = destroy,
            .get_idle_notification =
                [](wl_client *client, wl_resource *manager, std::uint32_t id, std::uint32_t timeout,
                   wl_resource *) { add_idle(client, manager, id, timeout, false); },
            .get_input_idle_notification =
                [](wl_client *client, wl_resource *manager, std::uint32_t id, std::uint32_t timeout,
                   wl_resource *) { add_idle(client, manager, id, timeout, true); },
        };
        auto *resource = wl_resource_create(client, &ext_idle_notifier_v1_interface,
                                            static_cast<int>(version), id);
        wl_resource_set_implementation(resource, &impl, data, nullptr);
    }

    static void bind_idle_inhibit(wl_client *client, void *data, std::uint32_t version,
                                  std::uint32_t id) {
        static const struct zwp_idle_inhibitor_v1_interface inhibitor{.destroy = destroy};
        static const struct zwp_idle_inhibit_manager_v1_interface impl{
            .destroy = destroy,
            .create_inhibitor =
                [](wl_client *client, wl_resource *manager, std::uint32_t id,
                   wl_resource *surface) {
                    struct Item {
                        Compositor &compositor;
                        Surface *surface;
                        bool counted;
                    };
                    auto *self = data_of<Compositor>(manager);
                    // Like Sway, which looks only once whether the window can be seen.
                    auto *item = new Item(*self, data_of<Surface>(surface),
                                          data_of<Surface>(surface)->mapped);
                    if (item->counted) {
                        self->inhibitors.push_back(item->surface);
                    }
                    auto *resource =
                        wl_resource_create(client, &zwp_idle_inhibitor_v1_interface, 1, id);
                    wl_resource_set_implementation(
                        resource, &inhibitor, item, [](wl_resource *resource) {
                            const std::unique_ptr<Item> gone(data_of<Item>(resource));
                            if (!gone->counted) {
                                return;
                            }
                            auto &all = gone->compositor.inhibitors;
                            if (const auto found = std::ranges::find(all, gone->surface);
                                found != all.end()) {
                                all.erase(found);
                            }
                        });
                },
        };
        auto *resource = wl_resource_create(client, &zwp_idle_inhibit_manager_v1_interface,
                                            static_cast<int>(version), id);
        wl_resource_set_implementation(resource, &impl, data, nullptr);
    }

    static void bind_output_power(wl_client *client, void *data, std::uint32_t version,
                                  std::uint32_t id) {
        static const struct zwlr_output_power_v1_interface power{
            .set_mode =
                [](wl_client *, wl_resource *resource, std::uint32_t mode) {
                    auto *self = data_of<Compositor>(resource);
                    ++self->power_requests;
                    for (const auto &item : self->powers) {
                        if (item->resource == resource) {
                            self->asleep[item->output] = mode == ZWLR_OUTPUT_POWER_V1_MODE_OFF;
                        }
                    }
                },
            .destroy = destroy,
        };
        static const struct zwlr_output_power_manager_v1_interface impl{
            .get_output_power =
                [](wl_client *client, wl_resource *manager, std::uint32_t id, wl_resource *output) {
                    auto *self = data_of<Compositor>(manager);
                    auto *resource =
                        wl_resource_create(client, &zwlr_output_power_v1_interface, 1, id);
                    self->powers.push_back(
                        std::make_unique<Power>(resource, data_of<Output>(output)->name));
                    wl_resource_set_implementation(resource, &power, self, [](wl_resource *gone) {
                        std::erase_if(data_of<Compositor>(gone)->powers,
                                      [&](const auto &item) { return item->resource == gone; });
                    });
                    zwlr_output_power_v1_send_mode(resource, ZWLR_OUTPUT_POWER_V1_MODE_ON);
                },
            .destroy = destroy,
        };
        auto *resource = wl_resource_create(client, &zwlr_output_power_manager_v1_interface,
                                            static_cast<int>(version), id);
        wl_resource_set_implementation(resource, &impl, data, nullptr);
    }

    static void bind_session_lock(wl_client *client, void *data, std::uint32_t version,
                                  std::uint32_t id) {
        static const struct ext_session_lock_surface_v1_interface surface_impl{
            .destroy = destroy,
            .ack_configure =
                [](wl_client *, wl_resource *resource, std::uint32_t serial) {
                    data_of<Surface>(resource)->acknowledge(serial);
                },
        };
        static const struct ext_session_lock_v1_interface lock_impl{
            .destroy =
                [](wl_client *, wl_resource *resource) {
                    auto &lock = data_of<Compositor>(resource)->lock;
                    if (lock.locked) {
                        wl_resource_post_error(resource, 0, "destroyed while locked");
                        return;
                    }
                    lock.taken_back = true;
                    wl_resource_destroy(resource);
                },
            .get_lock_surface =
                [](wl_client *client, wl_resource *lock, std::uint32_t id, wl_resource *surface,
                   wl_resource *output) {
                    auto *resource =
                        wl_resource_create(client, &ext_session_lock_surface_v1_interface,
                                           wl_resource_get_version(lock), id);
                    auto *target = take(surface, Surface::Role::lock, resource);
                    wl_resource_set_implementation(resource, &surface_impl, target, role_destroyed);
                    target->output = data_of<Output>(output);
                    if (target->output == nullptr) {
                        return;
                    }
                    for (const auto &other : target->compositor.surfaces) {
                        if (other.get() != target && other->role == Surface::Role::lock &&
                            other->output == target->output) {
                            wl_resource_post_error(lock, 3, "two lock windows on a monitor");
                        }
                    }
                    target->set_scale(target->output->scale);
                    target->configure(target->output->logical());
                },
            .unlock_and_destroy =
                [](wl_client *, wl_resource *resource) {
                    auto &lock = data_of<Compositor>(resource)->lock;
                    if (!lock.locked) {
                        wl_resource_post_error(resource, 1, "unlocked before it was locked");
                        return;
                    }
                    lock.locked = false;
                    lock.unlocked = true;
                    wl_resource_destroy(resource);
                },
        };
        static const struct ext_session_lock_manager_v1_interface impl{
            .destroy = destroy,
            .lock =
                [](wl_client *client, wl_resource *manager, std::uint32_t id) {
                    auto *self = data_of<Compositor>(manager);
                    auto *resource = wl_resource_create(client, &ext_session_lock_v1_interface,
                                                        wl_resource_get_version(manager), id);
                    self->lock.resource = resource;
                    wl_resource_set_implementation(resource, &lock_impl, self,
                                                   [](wl_resource *resource) {
                                                       auto *self = data_of<Compositor>(resource);
                                                       self->lock.resource = nullptr;
                                                   });
                    if (!self->allow_lock) {
                        ext_session_lock_v1_send_finished(resource);
                    }
                },
        };
        auto *resource = wl_resource_create(client, &ext_session_lock_manager_v1_interface,
                                            static_cast<int>(version), id);
        wl_resource_set_implementation(resource, &impl, data, nullptr);
    }

    // Clipboard

    static void bind_clipboard(wl_client *client, void *data, std::uint32_t version,
                               std::uint32_t id) {
        static const struct ext_data_control_source_v1_interface source_impl{
            .offer =
                [](wl_client *, wl_resource *source, const char *type) {
                    data_of<Compositor>(source)->source_types.emplace_back(type);
                },
            .destroy = destroy,
        };
        static const struct ext_data_control_device_v1_interface device_impl{
            .set_selection =
                [](wl_client *, wl_resource *device, wl_resource *source) {
                    auto *self = data_of<Compositor>(device);
                    if (self->data_source != nullptr && self->data_source != source) {
                        ext_data_control_source_v1_send_cancelled(self->data_source);
                    }
                    self->data_source = source;
                    self->clipboard.clear();
                    self->offer_selection();
                },
            .destroy = destroy,
            .set_primary_selection = [](wl_client *, wl_resource *, wl_resource *) {},
        };
        static const struct ext_data_control_manager_v1_interface impl{
            .create_data_source =
                [](wl_client *client, wl_resource *manager, std::uint32_t id) {
                    data_of<Compositor>(manager)->source_types.clear();
                    auto *resource =
                        wl_resource_create(client, &ext_data_control_source_v1_interface, 1, id);
                    wl_resource_set_implementation(resource, &source_impl,
                                                   data_of<Compositor>(manager),
                                                   [](wl_resource *resource) {
                                                       auto *self = data_of<Compositor>(resource);
                                                       if (self->data_source == resource) {
                                                           self->data_source = nullptr;
                                                       }
                                                   });
                },
            .get_data_device =
                [](wl_client *client, wl_resource *manager, std::uint32_t id, wl_resource *) {
                    auto *self = data_of<Compositor>(manager);
                    auto *resource =
                        wl_resource_create(client, &ext_data_control_device_v1_interface, 1, id);
                    wl_resource_set_implementation(
                        resource, &device_impl, self, [](wl_resource *resource) {
                            forget(data_of<Compositor>(resource)->data_devices_, resource);
                        });
                    self->data_devices_.push_back(resource);
                    self->offer_selection();
                },
            .destroy = destroy,
        };
        auto *resource = wl_resource_create(client, &ext_data_control_manager_v1_interface,
                                            static_cast<int>(version), id);
        wl_resource_set_implementation(resource, &impl, data, nullptr);
    }
};

// The compositor itself

// Remembers a buffer that is on the screen, to find out if the client writes to
// it.
struct Compositor::Held {
    wl_listener destroyed;
    Compositor *compositor;
    wl_resource *buffer;
    std::vector<std::uint32_t> copy;
};

Compositor::Compositor(Loop &loop) : Compositor(loop, Options()) {}

Compositor::Compositor(Loop &loop, Options options)
    : loop_(loop), options_(std::move(options)), display_(wl_display_create()) {
    wl_display_init_shm(display_);
    wl_display_add_shm_format(display_, WL_SHM_FORMAT_ABGR8888);
    wl_display_add_shm_format(display_, WL_SHM_FORMAT_XBGR8888);
    for (const std::string_view interface :
         {"wl_compositor", "zxdg_output_manager_v1", "wp_viewporter",
          "wp_fractional_scale_manager_v1", "zwlr_layer_shell_v1", "xdg_wm_base",
          "zxdg_decoration_manager_v1", "wp_single_pixel_buffer_manager_v1",
          "ext_background_effect_manager_v1", "wp_cursor_shape_manager_v1",
          "zwp_text_input_manager_v3", "xdg_activation_v1", "ext_idle_notifier_v1",
          "zwp_idle_inhibit_manager_v1", "zwlr_output_power_manager_v1",
          "ext_session_lock_manager_v1", "ext_data_control_manager_v1", "zwp_linux_dmabuf_v1"}) {
        if (!std::ranges::contains(options_.without, interface)) {
            announce(interface);
        }
    }
    if (options_.output) {
        add_output({.compositor = *this, .name = "TEST-1"});
    }
    if (options_.seat) {
        add_seat(WL_SEAT_CAPABILITY_POINTER | WL_SEAT_CAPABILITY_KEYBOARD |
                 WL_SEAT_CAPABILITY_TOUCH);
    }
    freeze(false);
    hook_ = loop_.on_prepare([this] {
        if (watch_) {
            wl_display_flush_clients(display_);
        }
    });
}

Compositor::~Compositor() {
    die();
}

void Compositor::die() {
    if (display_ != nullptr) {
        watch_ = {};
        dying_ = true;
        wl_display_destroy_clients(display_);
        wl_display_destroy(std::exchange(display_, nullptr));
    }
}

void Compositor::freeze(bool frozen) {
    if (frozen) {
        watch_ = {};
        return;
    }
    auto *events = wl_display_get_event_loop(display_);
    watch_ = std::move(
        *loop_.watch(wl_event_loop_get_fd(events), EPOLLIN, [this, events](std::uint32_t) {
            wl_event_loop_dispatch(events, 0);
            if (on_frame) {
                on_frame();
            }
            if (display_ != nullptr) {
                wl_display_flush_clients(display_);
            }
        }));
}

void Compositor::read_requests() {
    wl_event_loop_dispatch(wl_display_get_event_loop(display_), 0);
    wl_display_flush_clients(display_);
}

void Compositor::accept(Fd client) {
    wl_client_create(display_, client.release());
}

void Compositor::throw_out() {
    wl_client *client = nullptr;
    wl_client_for_each(client, wl_display_get_client_list(display_)) {
        wl_client_post_implementation_error(client, "not allowed");
    }
}

Fd Compositor::connect() {
    int ends[2];
    if (socketpair(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0, ends) != 0) {
        std::abort();
    }
    wl_client_create(display_, ends[0]);
    return Fd(ends[1]);
}

void Compositor::announce(std::string_view interface) {
    struct Offer {
        const wl_interface *interface;
        int version;
        wl_global_bind_func_t bind;
    };
    static const Offer offers[] = {
        {&wl_compositor_interface, 6, Binder::bind_compositor},
        {&zxdg_output_manager_v1_interface, 3, Binder::bind_output_details},
        {&wp_viewporter_interface, 1, Binder::bind_viewporter},
        {&wp_fractional_scale_manager_v1_interface, 1, Binder::bind_fractional_scale},
        {&zwlr_layer_shell_v1_interface, 5, Binder::bind_layer_shell},
        {&xdg_wm_base_interface, 6, Binder::bind_xdg_shell},
        {&zxdg_decoration_manager_v1_interface, 1, Binder::bind_decoration},
        {&wp_single_pixel_buffer_manager_v1_interface, 1, Binder::bind_single_pixel},
        {&ext_background_effect_manager_v1_interface, 1, Binder::bind_background_effect},
        {&wp_cursor_shape_manager_v1_interface, 1, Binder::bind_cursor_shape},
        {&zwp_text_input_manager_v3_interface, 1, Binder::bind_text_input},
        {&xdg_activation_v1_interface, 1, Binder::bind_activation},
        {&ext_idle_notifier_v1_interface, 2, Binder::bind_idle},
        {&zwp_idle_inhibit_manager_v1_interface, 1, Binder::bind_idle_inhibit},
        {&zwlr_output_power_manager_v1_interface, 1, Binder::bind_output_power},
        {&ext_session_lock_manager_v1_interface, 1, Binder::bind_session_lock},
        {&ext_data_control_manager_v1_interface, 1, Binder::bind_clipboard},
        {&zwp_linux_dmabuf_v1_interface, 4, Binder::bind_dmabuf},
        {&ext_foreign_toplevel_list_v1_interface, 1, Binder::bind_program_list},
        {&ext_foreign_toplevel_image_capture_source_manager_v1_interface, 1,
         Binder::bind_program_source},
        {&ext_image_copy_capture_manager_v1_interface, 1, Binder::bind_capture},
        {&zwlr_data_control_manager_v1_interface, 2, Binder::bind_clipboard},
    };
    for (const auto &offer : offers) {
        if (interface == offer.interface->name) {
            const auto chosen = options_.versions.find(interface);
            globals_[std::string(interface)] =
                wl_global_create(display_, offer.interface,
                                 chosen != options_.versions.end() ? chosen->second : offer.version,
                                 this, offer.bind);
        }
    }
}

void Compositor::withdraw(std::string_view interface) {
    const auto found = globals_.find(interface);
    if (found != globals_.end()) {
        // Real ones keep it for a while, for clients that are about to bind it.
        wl_global_remove(found->second);
        globals_.erase(found);
    }
}

Output &Compositor::add_output(Output output) {
    auto &added = *outputs.emplace_back(std::make_unique<Output>(std::move(output)));
    const auto chosen = options_.versions.find("wl_output");
    added.global = wl_global_create(display_, &wl_output_interface,
                                    chosen != options_.versions.end() ? chosen->second : 4, &added,
                                    Binder::bind_output);
    return added;
}

Output *Compositor::first_output() const {
    return outputs.empty() ? nullptr : outputs.front().get();
}

void Compositor::remove_output(Output &output, bool close_first) {
    const auto close_windows = [&] {
        for (const auto &surface : surfaces) {
            if (surface->output == &output) {
                surface->output = nullptr;
                if (surface->role == Surface::Role::layer) {
                    surface->close();
                }
            }
        }
    };
    if (close_first) {
        close_windows();
    }
    wl_global_remove(output.global);
    if (!close_first) {
        close_windows();
    }
    for (const auto *list : {&output.resources, &output.details}) {
        for (auto *resource : *list) {
            wl_resource_set_user_data(resource, nullptr);
        }
    }
    // Clients may still bind it.
    output.resources.clear();
    output.details.clear();
    const auto found = std::ranges::find(outputs, &output, &std::unique_ptr<Output>::get);
    removed_outputs_.push_back(std::move(*found));
    outputs.erase(found);
}

Seat &Compositor::add_seat(std::uint32_t capabilities) {
    auto &added = *seats.emplace_back(std::make_unique<Seat>(*this, capabilities));
    const auto chosen = options_.versions.find("wl_seat");
    added.global = wl_global_create(display_, &wl_seat_interface,
                                    chosen != options_.versions.end() ? chosen->second : 9, &added,
                                    Binder::bind_seat);
    return added;
}

void Compositor::remove_seat(Seat &seat) {
    wl_global_remove(seat.global);
    // Clients may use it until they hear that it is gone.
    const auto found = std::ranges::find(seats, &seat, &std::unique_ptr<Seat>::get);
    removed_seats_.push_back(std::move(*found));
    seats.erase(found);
}

Surface *Compositor::window(std::size_t index) const {
    for (const auto &surface : surfaces) {
        if (surface->role != Surface::Role::none && index-- == 0) {
            return surface.get();
        }
    }
    return nullptr;
}

std::size_t Compositor::window_count() const {
    return static_cast<std::size_t>(std::ranges::count_if(
        surfaces, [](const auto &surface) { return surface->role != Surface::Role::none; }));
}

void Compositor::surface_destroyed(Surface &surface) {
    if (surface.role != Surface::Role::none && !dying_) {
        faults.emplace_back("a surface was destroyed before its role");
    }
    for (auto *resource : {surface.role_resource, surface.shell_resource, surface.fractional}) {
        if (resource != nullptr) {
            wl_resource_set_user_data(resource, nullptr);
        }
    }
    for (const auto *list : {&surface.frames, &surface.pending.frames}) {
        for (auto *callback : *list) {
            wl_resource_set_user_data(callback, nullptr);
        }
    }
    for (const auto &seat : seats) {
        if (seat->cursor == &surface) {
            seat->cursor = nullptr;
        }
    }
    // A client that is gone loses its windows in any order.
    for (auto *popup : surface.popups) {
        popup->parent = nullptr;
    }
    if (surface.parent != nullptr) {
        std::erase(surface.parent->popups, &surface);
    }
    if (surface.buffer != nullptr) {
        release_buffer(surface.buffer);
    }
    std::erase_if(surfaces, [&](const auto &item) { return item.get() == &surface; });
}

Program &Compositor::add_program(Program program) {
    for (const auto *interface :
         {"ext_foreign_toplevel_list_v1", "ext_foreign_toplevel_image_capture_source_manager_v1",
          "ext_image_copy_capture_manager_v1"}) {
        if (!globals_.contains(interface) && !std::ranges::contains(options_.without, interface)) {
            announce(interface);
        }
    }
    auto &added = *programs.emplace_back(std::make_unique<Program>(std::move(program)));
    for (auto *list : program_lists_) {
        Binder::list_program(*this, list, added);
    }
    return added;
}

void Compositor::change_program(Program &program, std::uint32_t color, Size size) {
    const bool resized = program.size != size;
    program.color = color;
    program.size = size;
    for (const auto &capture : captures_) {
        if (capture->program == &program) {
            capture->changed = true;
            if (resized) {
                capture->describe();
            }
            capture->go_on();
        }
    }
}

void Compositor::remove_program(Program &program) {
    for (const auto &object : program_objects_) {
        if (object->program == &program) {
            object->program = nullptr;
            if (object->entry != nullptr) {
                ext_foreign_toplevel_handle_v1_send_closed(object->entry);
            }
        }
    }
    for (const auto &capture : captures_) {
        if (capture->program == &program) {
            capture->program = nullptr;
            ext_image_copy_capture_session_v1_send_stopped(capture->session);
        }
    }
    std::erase_if(programs, [&](const auto &item) { return item.get() == &program; });
}

void Compositor::hold_buffer(wl_resource *buffer, std::vector<std::uint32_t> copy) {
    auto &held = *held_.emplace_back(std::make_unique<Held>());
    held.compositor = this;
    held.buffer = buffer;
    held.copy = std::move(copy);
    held.destroyed.notify = [](wl_listener *listener, void *) {
        auto *held = reinterpret_cast<Held *>(listener);
        auto *self = held->compositor;
        for (const auto &surface : self->surfaces) {
            if (surface->buffer == held->buffer) {
                surface->buffer = nullptr;
            }
        }
        std::erase_if(self->held_, [&](const auto &item) { return item.get() == held; });
    };
    wl_resource_add_destroy_listener(buffer, &held.destroyed);
}

void Compositor::release_buffer(wl_resource *buffer) {
    const auto found =
        std::ranges::find(held_, buffer, [](const auto &item) { return item->buffer; });
    if (found == held_.end()) {
        return;
    }
    if (pixels_of(buffer).copy != (*found)->copy) {
        faults.emplace_back("the client changed a buffer that was in use");
    }
    wl_list_remove(&(*found)->destroyed.link);
    held_.erase(found);
    if (release != Release::never) {
        wl_buffer_send_release(buffer);
    }
}

void Compositor::set_blur(bool enabled) {
    blur_ = enabled;
    for (auto *effect : effects_) {
        ext_background_effect_manager_v1_send_capabilities(effect, enabled ? 1 : 0);
    }
}

void Compositor::finish_frames() {
    for (const auto &surface : surfaces) {
        surface->finish_frame();
    }
}

void Compositor::offer(std::map<std::string, std::string> data) {
    clipboard = std::move(data);
    if (auto *source = std::exchange(data_source, nullptr)) {
        ext_data_control_source_v1_send_cancelled(source);
    }
    offer_selection();
}

void Compositor::offer_selection() {
    static const struct ext_data_control_offer_v1_interface impl{
        .receive =
            [](wl_client *, wl_resource *resource, const char *type, int fd) {
                auto *self = data_of<Compositor>(resource);
                if (self->data_source != nullptr) {
                    ext_data_control_source_v1_send_send(self->data_source, type, fd);
                    close(fd);
                    return;
                }
                if (self->stall_clipboard) {
                    self->stalled.emplace_back(fd);
                    return;
                }
                const auto &data = self->clipboard[type];
                // Tests only copy what fits into a pipe, or do not care.
                fcntl(fd, F_SETFL, O_NONBLOCK);
                (void)!write(fd, data.data(), data.size());
                close(fd);
            },
        .destroy = destroy,
    };
    for (auto *device : data_devices_) {
        if (clipboard.empty() && data_source == nullptr) {
            ext_data_control_device_v1_send_selection(device, nullptr);
            continue;
        }
        auto *offer = wl_resource_create(wl_resource_get_client(device),
                                         &ext_data_control_offer_v1_interface, 1, 0);
        wl_resource_set_implementation(offer, &impl, this, nullptr);
        ext_data_control_device_v1_send_data_offer(device, offer);
        for (const auto &[type, data] : clipboard) {
            ext_data_control_offer_v1_send_offer(offer, type.c_str());
        }
        for (const auto &type : data_source ? source_types : std::vector<std::string>()) {
            ext_data_control_offer_v1_send_offer(offer, type.c_str());
        }
        ext_data_control_device_v1_send_selection(device, offer);
    }
}

void Compositor::finish_clipboard() {
    for (auto *device : std::exchange(data_devices_, {})) {
        ext_data_control_device_v1_send_finished(device);
    }
}

Fd Compositor::paste(const std::string &type) {
    int ends[2];
    if (pipe2(ends, O_CLOEXEC | O_NONBLOCK) != 0) {
        std::abort();
    }
    ext_data_control_source_v1_send_send(data_source, type.c_str(), ends[1]);
    close(ends[1]);
    return Fd(ends[0]);
}

// Input

void Seat::set_capabilities(std::uint32_t value) {
    capabilities = value;
    for (auto *resource : resources) {
        wl_seat_send_capabilities(resource, value);
    }
}

std::uint32_t Seat::enter(Surface &surface, double x, double y) {
    const auto serial = compositor.serial();
    for (auto *pointer : pointers) {
        wl_pointer_send_enter(pointer, serial, surface.resource, wl_fixed_from_double(x),
                              wl_fixed_from_double(y));
    }
    frame();
    return serial;
}

void Seat::leave(Surface &surface) {
    for (auto *pointer : pointers) {
        wl_pointer_send_leave(pointer, compositor.serial(), surface.resource);
    }
    frame();
}

void Seat::motion(double x, double y) {
    for (auto *pointer : pointers) {
        wl_pointer_send_motion(pointer, 1, wl_fixed_from_double(x), wl_fixed_from_double(y));
    }
    frame();
}

std::uint32_t Seat::button(std::uint32_t button, bool pressed) {
    const auto serial = compositor.serial();
    for (auto *pointer : pointers) {
        wl_pointer_send_button(pointer, serial, 1, button, pressed ? 1 : 0);
    }
    frame();
    return serial;
}

void Seat::frame() {
    for (auto *pointer : pointers) {
        if (wl_resource_get_version(pointer) >= WL_POINTER_FRAME_SINCE_VERSION) {
            wl_pointer_send_frame(pointer);
        }
    }
}

void Seat::focus(Surface &surface) {
    wl_array keys;
    wl_array_init(&keys);
    for (auto *keyboard : keyboards) {
        wl_keyboard_send_enter(keyboard, compositor.serial(), surface.resource, &keys);
        wl_keyboard_send_modifiers(keyboard, compositor.serial(), 0, 0, 0, 0);
    }
    wl_array_release(&keys);
}

void Seat::unfocus(Surface &surface) {
    for (auto *keyboard : keyboards) {
        wl_keyboard_send_leave(keyboard, compositor.serial(), surface.resource);
    }
}

std::uint32_t Seat::key(std::uint32_t key, bool pressed) {
    const auto serial = compositor.serial();
    for (auto *keyboard : keyboards) {
        wl_keyboard_send_key(keyboard, serial, 1, key, pressed ? 1 : 0);
    }
    return serial;
}

void Seat::modifiers(std::uint32_t held, std::uint32_t locked, std::uint32_t layout) {
    for (auto *keyboard : keyboards) {
        wl_keyboard_send_modifiers(keyboard, compositor.serial(), held, 0, locked, layout);
    }
}

void Seat::text_enter(Surface &surface) {
    for (auto *input : text_inputs) {
        zwp_text_input_v3_send_enter(input, surface.resource);
    }
}

void Seat::text_leave(Surface &surface) {
    for (auto *input : text_inputs) {
        zwp_text_input_v3_send_leave(input, surface.resource);
    }
}

void Seat::text_done(std::uint32_t serial) {
    for (auto *input : text_inputs) {
        zwp_text_input_v3_send_done(input, serial);
    }
}

} // namespace minnow::test
