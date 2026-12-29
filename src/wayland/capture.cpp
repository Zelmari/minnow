#include "wayland/capture.hpp"

#include "base/limits.hpp"
#include "wayland/internal.hpp"
#include "wayland/shared_memory.hpp"

#include <algorithm>
#include <array>
#include <optional>
#include <utility>

namespace minnow::wayland {
namespace {

// A window may change its size while its picture is taken.
constexpr int most_attempts = 4;

// The best first: with alpha, as windows may be partly clear. Reading the others costs
// no more, as only the order of the bytes differs.
constexpr std::array<std::uint32_t, 4> formats{WL_SHM_FORMAT_ARGB8888, WL_SHM_FORMAT_ABGR8888,
                                               WL_SHM_FORMAT_XRGB8888, WL_SHM_FORMAT_XBGR8888};

} // namespace

struct Capture::State {
    State(Connection &connection, Done callback, Allow allowed)
        : connection(connection), done(std::move(callback)), allow(std::move(allowed)) {}

    // The callback may destroy this.
    void finish(Result<Image> image) {
        if (const auto callback = std::exchange(done, {})) {
            callback(std::move(image));
        }
    }

    void take() {
        if (!format) {
            finish(failure("The compositor only offers pictures of windows in unknown formats"));
            return;
        }
        const auto bytes = std::uint64_t{size.width > 0 ? static_cast<unsigned>(size.width) : 0U} *
                           (size.height > 0 ? static_cast<unsigned>(size.height) : 0U) * 4;
        // The same rule as for live pictures, and the memory that the CPU can spare.
        const auto side = static_cast<int>(limits::image_side);
        if (bytes == 0 || bytes > limits::image_bytes || size.width > side || size.height > side) {
            finish(failure("The window is too large for a picture, or has no size"));
            return;
        }
        waiting = allow && !allow(static_cast<std::size_t>(bytes)) ? bytes : 0;
        if (waiting > 0) {
            return;
        }
        if (++attempts > most_attempts) {
            finish(failure("The window keeps changing its size"));
            return;
        }
        auto created = ReadableBuffer::create(connection, size, *format);
        if (!created) {
            finish(std::unexpected(std::move(created.error())));
            return;
        }
        buffer = std::move(*created);
        captured = {
            .pixels = buffer->pixels(),
            .size = size,
            .opaque = *format == WL_SHM_FORMAT_XRGB8888 || *format == WL_SHM_FORMAT_XBGR8888,
            .swapped = *format == WL_SHM_FORMAT_ABGR8888 || *format == WL_SHM_FORMAT_XBGR8888};
        frame.reset(ext_image_copy_capture_session_v1_create_frame(session.get()));
        ext_image_copy_capture_frame_v1_add_listener(frame.get(), &frame_events, this);
        ext_image_copy_capture_frame_v1_attach_buffer(frame.get(), buffer->object());
        ext_image_copy_capture_frame_v1_damage_buffer(frame.get(), 0, 0, size.width, size.height);
        ext_image_copy_capture_frame_v1_capture(frame.get());
    }

    static void buffer_size(State &self, std::uint32_t width, std::uint32_t height) {
        // One more than the most, so that take() notices.
        constexpr auto most = static_cast<std::uint32_t>(limits::image_side) + 1;
        self.size = {static_cast<int>(std::min(width, most)),
                     static_cast<int>(std::min(height, most))};
    }
    static void shm_format(State &self, std::uint32_t offered) {
        const auto rank = [](std::uint32_t value) { return std::ranges::find(formats, value); };
        if (rank(offered) != formats.end() &&
            (!self.format || rank(offered) < rank(*self.format))) {
            self.format = offered;
        }
    }
    static void constraints_done(State &self) {
        // Also comes when they change. A frame that is on its way fails then.
        if (!self.frame && self.waiting == 0) {
            self.take();
        }
    }
    static void stopped(State &self) { self.finish(failure("The window is gone", gone)); }

    static void transform(State &self, std::uint32_t transform) {
        self.captured.transform = transform;
    }
    static void ready(State &self) { self.finish(self.captured); }
    static void failed(State &self, std::uint32_t reason) {
        self.frame.reset();
        if (reason == EXT_IMAGE_COPY_CAPTURE_FRAME_V1_FAILURE_REASON_BUFFER_CONSTRAINTS) {
            self.take();
        } else {
            self.finish(failure("The compositor could not take a picture of the window"));
        }
    }

    static constexpr ext_image_copy_capture_session_v1_listener session_events{
        .buffer_size = Callback<buffer_size>::call,
        .shm_format = Callback<shm_format>::call,
        .dmabuf_device = ignore,
        .dmabuf_format = ignore,
        .done = Callback<constraints_done>::call,
        .stopped = Callback<stopped>::call,
    };
    static constexpr ext_image_copy_capture_frame_v1_listener frame_events{
        .transform = Callback<transform>::call,
        .damage = ignore,
        .presentation_time = ignore,
        .ready = Callback<ready>::call,
        .failed = Callback<failed>::call,
    };

    Connection &connection;
    Done done;
    Allow allow;
    Owned<ext_image_copy_capture_session_v1> session;
    Owned<ext_image_copy_capture_frame_v1> frame;
    std::unique_ptr<ReadableBuffer> buffer;
    Size size;
    std::optional<std::uint32_t> format;
    Image captured;
    int attempts = 0;
    std::size_t waiting = 0;
};

Capture::Capture(std::unique_ptr<State> state) noexcept : state_(std::move(state)) {}
Capture::~Capture() = default;

void Capture::go_on() {
    if (state_->waiting > 0) {
        state_->take();
    }
}

std::size_t Capture::waiting() const noexcept {
    return state_->waiting;
}

bool Capture::supported(const Connection &connection) noexcept {
    return connection.supports(Protocol::image_capture) &&
           connection.supports(Protocol::window_source);
}

Result<std::unique_ptr<Capture>> Capture::window(Connection &connection,
                                                 ext_foreign_toplevel_handle_v1 *toplevel,
                                                 Done done, Allow allow) {
    auto &internal = connection.internal();
    auto *sources = internal.manager<ext_foreign_toplevel_image_capture_source_manager_v1>();
    auto *manager = internal.manager<ext_image_copy_capture_manager_v1>();
    if (sources == nullptr || manager == nullptr) {
        return internal.missing("A picture of a window", sources == nullptr
                                                             ? Protocol::window_source
                                                             : Protocol::image_capture);
    }
    auto state = std::make_unique<State>(connection, std::move(done), std::move(allow));
    const Owned<ext_image_capture_source_v1> source(
        ext_foreign_toplevel_image_capture_source_manager_v1_create_source(sources, toplevel));
    state->session.reset(
        ext_image_copy_capture_manager_v1_create_session(manager, source.get(), 0));
    ext_image_copy_capture_session_v1_add_listener(state->session.get(), &State::session_events,
                                                   state.get());
    return std::unique_ptr<Capture>(new Capture(std::move(state)));
}

} // namespace minnow::wayland
