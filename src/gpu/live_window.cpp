#include "gpu/live_window.hpp"

#include "base/limits.hpp"
#include "ext-foreign-toplevel-list-v1-client.h"
#include "ext-image-capture-source-v1-client.h"
#include "ext-image-copy-capture-v1-client.h"
#include "wayland/protocols.hpp"

#include <algorithm>
#include <cstring>
#include <string>
#include <utility>

namespace minnow::gpu {

using wayland::Callback, wayland::Owned;
using SourceManager = ext_foreign_toplevel_image_capture_source_manager_v1;
using CaptureManager = ext_image_copy_capture_manager_v1;

// Asks for the list of windows. It must not be destroyed while the compositor may
// still send a new window, or libwayland gives up the connection. So it outlives its
// owner a little.
struct LiveWindow::Search {
    struct Toplevel {
        Search &search;
        Owned<ext_foreign_toplevel_handle_v1> object;
    };
    LiveWindow *owner; // null when it is over
    Owned<ext_foreign_toplevel_list_v1> list;
    std::vector<std::unique_ptr<Toplevel>> toplevels{};
};

struct LiveWindow::Events {
    static void toplevel(Search &search, ext_foreign_toplevel_handle_v1 *object) {
        Owned<ext_foreign_toplevel_handle_v1> owned(object);
        if (search.owner != nullptr) {
            auto &added = *search.toplevels.emplace_back(
                std::make_unique<Search::Toplevel>(search, std::move(owned)));
            ext_foreign_toplevel_handle_v1_add_listener(object, &one, &added);
        }
    }
    static void identifier(Search::Toplevel &toplevel, const char *text) {
        if (auto *owner = toplevel.search.owner; owner != nullptr && owner->identifier_ == text) {
            owner->found(toplevel.object.get());
        }
    }
    static constexpr ext_foreign_toplevel_list_v1_listener list{
        .toplevel = Callback<toplevel>::call,
        .finished = wayland::ignore,
    };
    static constexpr ext_foreign_toplevel_handle_v1_listener one{
        .closed = wayland::ignore,
        .done = wayland::ignore,
        .title = wayland::ignore,
        .app_id = wayland::ignore,
        .identifier = Callback<identifier>::call,
    };

    static void buffer_size(LiveWindow &self, std::uint32_t width, std::uint32_t height) {
        // One more than the most, so that done() notices.
        constexpr auto most = static_cast<std::uint32_t>(limits::image_side) + 1;
        self.next_.width = static_cast<int>(std::min(width, most));
        self.next_.height = static_cast<int>(std::min(height, most));
    }
    static void dmabuf_format(LiveWindow &self, std::uint32_t format, wl_array *modifiers) {
        // Transparency is better, but not every window has it.
        if (format != argb8888 && (format != xrgb8888 || self.next_.format == argb8888)) {
            return;
        }
        self.next_.format = format;
        self.next_.modifiers.resize(modifiers->size / sizeof(std::uint64_t));
        std::memcpy(self.next_.modifiers.data(), modifiers->data,
                    self.next_.modifiers.size() * sizeof(std::uint64_t));
    }
    static void done(LiveWindow &self) {
        self.renewed_ = true;
        self.next_.modifiers.shrink_to_fit();
        Wanted next = std::exchange(self.next_, {});
        if (next.format == 0 || next.width == 0 || next.height == 0) {
            self.end("The compositor has no pictures of windows for the GPU");
            return;
        }
        // The other program decides the size, and so how much graphics memory it takes.
        if (std::max(next.width, next.height) > static_cast<int>(limits::image_side)) {
            const auto problem =
                "The window is larger than " + std::to_string(limits::image_side) + " pixels";
            self.end(problem.c_str());
            return;
        }
        if (next != self.wanted_) {
            self.wanted_ = std::move(next);
            self.kind_++;
        }
        self.known_ = true;
        self.capture();
    }
    static void stopped(LiveWindow &self) { self.end(nullptr); }
    static constexpr ext_image_copy_capture_session_v1_listener session{
        .buffer_size = Callback<buffer_size>::call,
        .shm_format = wayland::ignore,
        .dmabuf_device = wayland::ignore,
        .dmabuf_format = Callback<dmabuf_format>::call,
        .done = Callback<done>::call,
        .stopped = Callback<stopped>::call,
    };

    static void ready(LiveWindow &self) {
        self.frame_.reset();
        self.newest_ = std::exchange(self.filling_, nullptr);
        self.changed_.start({});
    }
    static void failed(LiveWindow &self, std::uint32_t reason) {
        self.frame_.reset();
        self.filling_ = nullptr;
        if (reason == EXT_IMAGE_COPY_CAPTURE_FRAME_V1_FAILURE_REASON_STOPPED) {
            self.end(nullptr);
        } else if (reason == EXT_IMAGE_COPY_CAPTURE_FRAME_V1_FAILURE_REASON_BUFFER_CONSTRAINTS) {
            // Try again with what the compositor wants now, or once it has told us.
            self.asked_ = true;
            self.known_ = self.renewed_;
            self.capture();
        }
        // Otherwise the next call of picture() tries again.
    }
    static constexpr ext_image_copy_capture_frame_v1_listener frame{
        .transform = wayland::ignore,
        .damage = wayland::ignore,
        .presentation_time = wayland::ignore,
        .ready = Callback<ready>::call,
        .failed = Callback<failed>::call,
    };
};

LiveWindow::LiveWindow(Sharing &sharing, std::string identifier, Reason reason,
                       std::function<void()> changed)
    : sharing_(sharing), identifier_(std::move(identifier)), reason_(std::move(reason)),
      changed_(sharing.connection().loop(), std::move(changed)),
      quiet_(sharing.connection().loop(), [this] { rest(); }), use_(sharing.gpu().use(reason_)),
      on_lost_(sharing.gpu().on_lost.listen([this](const Error &) { start_again(); })) {}

LiveWindow::~LiveWindow() {
    stop_search();
}

const Picture *LiveWindow::picture() {
    asked_ = true;
    resting_ = false;
    if (state_ == State::idle) {
        search();
    } else if (newest_ == nullptr || open(*newest_)) {
        capture();
    }
    if (state_ != State::over) {
        quiet_.start(sharing_.rest_after, sharing_.rest_after);
    }
    return newest_ != nullptr ? newest_->picture.get() : nullptr;
}

// Sharing may still hold one of them while it passes on the answer of the compositor, but
// no picture may outlive the use of the GPU.
template <class Which> void LiveWindow::drop_buffers(const Which &which) {
    std::erase_if(buffers_, [&](const auto &buffer) {
        if (!which(*buffer)) {
            return false;
        }
        buffer->picture.reset();
        return true;
    });
}

// Both programs still have the memory of the pictures, and the compositor can go on
// writing into it.
void LiveWindow::rest() {
    if (std::ranges::any_of(buffers_,
                            [](const auto &buffer) { return buffer->object == nullptr; })) {
        return; // The answer of the compositor goes on from here.
    }
    resting_ = true;
    if (!use_.active()) {
        return;
    }
    drop_buffers(
        [this](const Buffer &buffer) { return &buffer != newest_ && &buffer != filling_; });
    for (const auto &buffer : buffers_) {
        if (buffer->picture != nullptr) {
            auto shared = buffer->picture->share();
            if (!shared) {
                start_again();
                return;
            }
            buffer->resting = std::move(*shared);
            buffer->picture.reset();
        }
    }
    use_ = sharing_.gpu().use(reason_);
}

// False if there is no picture for now.
bool LiveWindow::open(Buffer &buffer) {
    if (buffer.picture != nullptr) {
        return true;
    }
    const auto device = use_.device();
    if (!device) {
        return false; // The window that shows it says why.
    }
    auto opened = (*device)->open(std::move(buffer.resting));
    if (!opened) {
        start_again();
        return false;
    }
    buffer.picture = std::move(*opened);
    return true;
}

void LiveWindow::start_again() {
    frame_.reset();
    newest_ = filling_ = nullptr;
    drop_buffers([](const Buffer &) { return true; });
    use_ = sharing_.gpu().use(reason_);
    if (state_ == State::running) {
        start_session();
    }
}

void LiveWindow::search() {
    auto &connection = sharing_.connection();
    Owned<ext_foreign_toplevel_list_v1> list(
        connection.bind<ext_foreign_toplevel_list_v1>(ext_foreign_toplevel_list_v1_interface, 1));
    if (list == nullptr ||
        connection.version(ext_foreign_toplevel_image_capture_source_manager_v1_interface.name) ==
            0 ||
        connection.version(ext_image_copy_capture_manager_v1_interface.name) == 0) {
        end("This compositor cannot show windows in other windows");
        return;
    }
    state_ = State::searching;
    search_ = std::make_shared<Search>(this, std::move(list));
    ext_foreign_toplevel_list_v1_add_listener(search_->list.get(), &Events::list, search_.get());
    // By then, all windows have been named.
    connection.after_sync([search = search_] {
        if (search->owner != nullptr) {
            search->owner->end(nullptr);
        }
    });
}

void LiveWindow::stop_search() {
    if (search_ == nullptr) {
        return;
    }
    search_->owner = nullptr;
    search_->toplevels.clear();
    ext_foreign_toplevel_list_v1_stop(search_->list.get());
    sharing_.connection().after_sync([search = std::move(search_)] {});
}

void LiveWindow::found(ext_foreign_toplevel_handle_v1 *toplevel) {
    const Owned<SourceManager> manager(sharing_.connection().bind<SourceManager>(
        ext_foreign_toplevel_image_capture_source_manager_v1_interface, 1));
    if (manager == nullptr) {
        end(nullptr);
        return;
    }
    source_.reset(ext_foreign_toplevel_image_capture_source_manager_v1_create_source(manager.get(),
                                                                                     toplevel));
    state_ = State::running;
    stop_search();
    start_session();
}

void LiveWindow::start_session() {
    session_.reset();
    known_ = false;
    next_ = {};
    const Owned<CaptureManager> manager(
        sharing_.connection().bind<CaptureManager>(ext_image_copy_capture_manager_v1_interface, 1));
    if (manager == nullptr) {
        end(nullptr);
        return;
    }
    session_.reset(
        ext_image_copy_capture_manager_v1_create_session(manager.get(), source_.get(), 0));
    ext_image_copy_capture_session_v1_add_listener(session_.get(), &Events::session, this);
}

void LiveWindow::capture() {
    if (state_ != State::running || !asked_ || !known_ || frame_ != nullptr) {
        return;
    }
    if (resting_) {
        // Whoever shows it paints again. If nobody does, there is no need for a picture.
        changed_.start({});
        return;
    }
    const auto device = use_.device();
    if (!device) {
        return; // The window that shows it says why.
    }
    // The newest one is shown until there is another, even if it has the wrong size.
    drop_buffers(
        [this](const Buffer &buffer) { return &buffer != newest_ && buffer.kind != kind_; });
    const auto free = std::ranges::find_if(
        buffers_, [this](const auto &buffer) { return buffer.get() != newest_; });
    if (free == buffers_.end()) {
        add(**device);
        return;
    }
    if ((*free)->object == nullptr) {
        return; // It is on its way.
    }
    filling_ = free->get();
    asked_ = renewed_ = false;
    frame_.reset(ext_image_copy_capture_session_v1_create_frame(session_.get()));
    ext_image_copy_capture_frame_v1_add_listener(frame_.get(), &Events::frame, this);
    ext_image_copy_capture_frame_v1_attach_buffer(frame_.get(), filling_->object.get());
    ext_image_copy_capture_frame_v1_damage_buffer(frame_.get(), 0, 0, wanted_.width,
                                                  wanted_.height);
    ext_image_copy_capture_frame_v1_capture(frame_.get());
}

void LiveWindow::add(Device &device) {
    auto picture = device.create(wanted_.width, wanted_.height, wanted_.format, wanted_.modifiers);
    if (!picture) {
        end(picture.error().message.c_str());
        return;
    }
    const auto buffer = std::make_shared<Buffer>(std::move(*picture), Dmabuf{}, nullptr, kind_);
    const auto offered =
        sharing_.offer(*buffer->picture, buffer, [this, &to = *buffer](Owned<wl_buffer> object) {
            if (object == nullptr) {
                end("The compositor does not take pictures from the GPU");
                return;
            }
            to.object = std::move(object);
            capture();
            if (!quiet_.running()) {
                quiet_.start(sharing_.rest_after, sharing_.rest_after);
            }
        });
    if (!offered) {
        end(offered.error().message.c_str());
        return;
    }
    buffers_.push_back(buffer);
}

void LiveWindow::end(const char *problem) {
    state_ = State::over;
    quiet_.stop();
    frame_.reset();
    session_.reset();
    source_.reset();
    stop_search();
    newest_ = nullptr;
    changed_.start({});
    filling_ = nullptr;
    drop_buffers([](const Buffer &) { return true; });
    use_ = {};
    if (problem != nullptr) {
        sharing_.report(reason_, problem);
    }
}

} // namespace minnow::gpu
