#pragma once

#include "support/compositor.hpp"

#include "ext-image-capture-source-v1-server.h"
#include "ext-image-copy-capture-v1-server.h"

#include <cstdint>
#include <functional>
#include <string>
#include <vector>

namespace minnow::test {

// Adds pictures of windows to the compositor of a test, which decides what
// happens to each request for one.
class CaptureServer {
  public:
    explicit CaptureServer(Compositor &compositor) : compositor_(compositor) {
        auto *display = wl_global_get_display(compositor.outputs.front()->global);
        wl_global_create(display, &ext_foreign_toplevel_image_capture_source_manager_v1_interface,
                         1, this, bind_sources);
        wl_global_create(display, &ext_image_copy_capture_manager_v1_interface, 1, this,
                         bind_manager);
    }

    // What the window looks like: one color, with a darker right half.
    int width = 400, height = 200;
    std::vector<std::uint32_t> formats{WL_SHM_FORMAT_XRGB8888, WL_SHM_FORMAT_ARGB8888};
    std::uint32_t color = 0xff8040c0;

    // Decides about a request. Without it, the picture is sent.
    std::function<void()> on_capture;

    void send_constraints() const {
        ext_image_copy_capture_session_v1_send_buffer_size(
            session, static_cast<std::uint32_t>(width), static_cast<std::uint32_t>(height));
        for (const auto format : formats) {
            ext_image_copy_capture_session_v1_send_shm_format(session, format);
        }
        ext_image_copy_capture_session_v1_send_done(session);
    }
    void send_picture(std::uint32_t transform = WL_OUTPUT_TRANSFORM_NORMAL) {
        auto *memory = wl_shm_buffer_get(buffer);
        if (wl_shm_buffer_get_width(memory) != width ||
            wl_shm_buffer_get_height(memory) != height) {
            compositor_.faults.emplace_back("the buffer has another size than the window");
            return;
        }
        used_format = wl_shm_buffer_get_format(memory);
        wl_shm_buffer_begin_access(memory);
        auto *pixels = static_cast<std::uint32_t *>(wl_shm_buffer_get_data(memory));
        for (int y = 0; y < height; ++y) {
            for (int x = 0; x < width; ++x) {
                pixels[y * width + x] = x < width / 2 ? color : 0xff000000;
            }
        }
        wl_shm_buffer_end_access(memory);
        ext_image_copy_capture_frame_v1_send_transform(frame, transform);
        ext_image_copy_capture_frame_v1_send_ready(frame);
    }
    void fail(std::uint32_t reason) const {
        ext_image_copy_capture_frame_v1_send_failed(frame, reason);
    }

    wl_resource *session = nullptr, *frame = nullptr, *buffer = nullptr;
    int captures = 0;
    std::uint32_t used_format = 0;

  private:
    static CaptureServer &self(wl_resource *resource) {
        return *static_cast<CaptureServer *>(wl_resource_get_user_data(resource));
    }
    static void destroy(wl_client *, wl_resource *resource) { wl_resource_destroy(resource); }

    static void bind_sources(wl_client *client, void *data, std::uint32_t, std::uint32_t id) {
        static constexpr struct ext_foreign_toplevel_image_capture_source_manager_v1_interface
            requests{.create_source =
                         [](wl_client *client, wl_resource *, std::uint32_t id, wl_resource *) {
                             static constexpr struct ext_image_capture_source_v1_interface source{
                                 .destroy = destroy};
                             auto *resource = wl_resource_create(
                                 client, &ext_image_capture_source_v1_interface, 1, id);
                             wl_resource_set_implementation(resource, &source, nullptr, nullptr);
                         },
                     .destroy = destroy};
        auto *resource = wl_resource_create(
            client, &ext_foreign_toplevel_image_capture_source_manager_v1_interface, 1, id);
        wl_resource_set_implementation(resource, &requests, data, nullptr);
    }

    static void bind_manager(wl_client *client, void *data, std::uint32_t, std::uint32_t id) {
        static constexpr struct ext_image_copy_capture_manager_v1_interface requests{
            .create_session = [](wl_client *client, wl_resource *resource, std::uint32_t id,
                                 wl_resource *,
                                 std::uint32_t) { self(resource).add_session(client, id); },
            .create_pointer_cursor_session = nullptr,
            .destroy = destroy};
        auto *resource =
            wl_resource_create(client, &ext_image_copy_capture_manager_v1_interface, 1, id);
        wl_resource_set_implementation(resource, &requests, data, nullptr);
    }

    void add_session(wl_client *client, std::uint32_t id) {
        static constexpr struct ext_image_copy_capture_session_v1_interface requests{
            .create_frame = [](wl_client *client, wl_resource *resource,
                               std::uint32_t id) { self(resource).add_frame(client, id); },
            .destroy = destroy};
        session = wl_resource_create(client, &ext_image_copy_capture_session_v1_interface, 1, id);
        wl_resource_set_implementation(session, &requests, this, [](wl_resource *resource) {
            if (auto &server = self(resource); server.session == resource) {
                server.session = nullptr;
            }
        });
        send_constraints();
    }

    void add_frame(wl_client *client, std::uint32_t id) {
        static constexpr struct ext_image_copy_capture_frame_v1_interface requests{
            .destroy = destroy,
            .attach_buffer = [](wl_client *, wl_resource *resource,
                                wl_resource *buffer) { self(resource).buffer = buffer; },
            .damage_buffer = [](wl_client *, wl_resource *, std::int32_t, std::int32_t,
                                std::int32_t, std::int32_t) {},
            .capture =
                [](wl_client *, wl_resource *resource) {
                    auto &server = self(resource);
                    ++server.captures;
                    if (server.on_capture) {
                        server.on_capture();
                    } else {
                        server.send_picture();
                    }
                }};
        if (frame != nullptr) {
            compositor_.faults.emplace_back("a second frame before the first was destroyed");
        }
        frame = wl_resource_create(client, &ext_image_copy_capture_frame_v1_interface, 1, id);
        wl_resource_set_implementation(frame, &requests, this, [](wl_resource *resource) {
            if (auto &server = self(resource); server.frame == resource) {
                server.frame = nullptr;
            }
        });
    }

    Compositor &compositor_;
};

} // namespace minnow::test
