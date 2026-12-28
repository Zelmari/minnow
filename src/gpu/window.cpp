#include "gpu/window.hpp"

#include "linux-dmabuf-v1-client.h"
#include "wayland/protocols.hpp"

#include <algorithm>
#include <cerrno>
#include <cstddef>
#include <cstring>
#include <unistd.h>
#include <utility>

namespace minnow::gpu {

using wayland::Callback, wayland::Damage, wayland::Frame, wayland::Owned, wayland::Size;

// Sharing

struct Sharing::Events {
    static void format_table(Sharing &self, int file, std::uint32_t size) {
        const Fd fd(file);
        struct Format {
            std::uint32_t format, unused;
            std::uint64_t modifier;
        };
        self.table_.clear();
        // Reading it as mapped memory would end Minnow if the file is shorter.
        std::vector<Format> formats(std::min<std::size_t>(size / sizeof(Format), 65536));
        const ssize_t length = pread(fd.get(), formats.data(), formats.size() * sizeof(Format), 0);
        const std::size_t count =
            static_cast<std::size_t>(std::max<ssize_t>(length, 0)) / sizeof(Format);
        for (std::size_t i = 0; i < count; i++) {
            if (formats[i].format == argb8888) {
                self.table_.push_back({static_cast<std::uint16_t>(i), formats[i].modifier});
            }
        }
    }

    static void main_device(Sharing &self, wl_array *device) {
        dev_t number = 0;
        if (device->size == sizeof number) {
            std::memcpy(&number, device->data, sizeof number);
            self.gpu_.prefer(number);
        }
    }

    static void tranche_formats(Sharing &self, wl_array *indices) {
        for (std::size_t at = 0; at + 2 <= indices->size; at += 2) {
            std::uint16_t index = 0;
            std::memcpy(&index, static_cast<const std::byte *>(indices->data) + at, sizeof index);
            const auto found = std::ranges::find(self.table_, index, &Entry::index);
            if (found != self.table_.end() && !std::ranges::contains(self.next_, found->modifier)) {
                self.next_.push_back(found->modifier);
            }
        }
    }

    static void done(Sharing &self) {
        self.modifiers_ = std::exchange(self.next_, {});
        if (!std::exchange(self.known_, true)) {
            self.on_known.emit();
        }
    }

    static constexpr zwp_linux_dmabuf_feedback_v1_listener feedback{
        .done = Callback<done>::call,
        .format_table = Callback<format_table>::call,
        .main_device = Callback<main_device>::call,
        .tranche_done = wayland::ignore,
        .tranche_target_device = wayland::ignore,
        .tranche_formats = Callback<tranche_formats>::call,
        .tranche_flags = wayland::ignore,
    };

    static void answered(Offer &offer, wl_buffer *object) {
        Owned<wl_buffer> buffer(object);
        const auto done = std::move(offer.done);
        const auto asking = offer.asking.lock();
        if (offer.sharing != nullptr) {
            std::erase_if(offer.sharing->offers_,
                          [&](const auto &item) { return item.get() == &offer; });
        }
        if (asking != nullptr) {
            done(std::move(buffer));
        }
    }
    static void failed(Offer &offer) { answered(offer, nullptr); }

    static constexpr zwp_linux_buffer_params_v1_listener offered{
        .created = Callback<answered>::call,
        .failed = Callback<failed>::call,
    };
};

Sharing::Sharing(wayland::Connection &connection, Gpu &gpu) : connection_(connection), gpu_(gpu) {
    // Older versions do not say which GPU the compositor uses.
    constexpr std::uint32_t version = 4;
    if (connection.version(zwp_linux_dmabuf_v1_interface.name) >= version) {
        manager_.reset(
            connection.bind<zwp_linux_dmabuf_v1>(zwp_linux_dmabuf_v1_interface, version));
    }
    if (manager_ == nullptr) {
        known_ = true;
        return;
    }
    feedback_.reset(zwp_linux_dmabuf_v1_get_default_feedback(manager_.get()));
    zwp_linux_dmabuf_feedback_v1_add_listener(feedback_.get(), &Events::feedback, this);
}

Sharing::~Sharing() {
    // If an offer were destroyed right before its answer comes, libwayland would give
    // up the connection.
    for (const auto &offer : offers_) {
        offer->sharing = nullptr;
    }
    if (!offers_.empty()) {
        connection_.after_sync([offers = std::move(offers_)] {});
    }
}

Result<void> Sharing::offer(const Picture &picture, std::weak_ptr<void> asking, Done done) {
    const auto dmabuf = picture.share();
    if (!dmabuf) {
        return std::unexpected(dmabuf.error());
    }
    auto &offer = *offers_.emplace_back(std::make_shared<Offer>(
        this, Owned<zwp_linux_buffer_params_v1>(zwp_linux_dmabuf_v1_create_params(manager_.get())),
        std::move(asking), std::move(done)));
    auto *object = offer.object.get();
    zwp_linux_buffer_params_v1_add_listener(object, &Events::offered, &offer);
    for (int i = 0; i < dmabuf->plane_count; i++) {
        const auto &plane = dmabuf->planes[static_cast<std::size_t>(i)];
        zwp_linux_buffer_params_v1_add(object, plane.fd.get(), static_cast<std::uint32_t>(i),
                                       plane.offset, plane.stride,
                                       static_cast<std::uint32_t>(dmabuf->modifier >> 32),
                                       static_cast<std::uint32_t>(dmabuf->modifier));
    }
    // Creating it at once would end the connection if the compositor refuses it.
    zwp_linux_buffer_params_v1_create(object, dmabuf->width, dmabuf->height, dmabuf->format, 0);
    return {};
}

void Sharing::report(const Reason &reason, const std::string &problem, const char *effect) {
    if (std::ranges::contains(reported_, problem)) {
        return;
    }
    reported_.push_back(problem);
    const std::string what = explain({&reason, 1});
    connection_.report(Error{effect != nullptr
                                 ? problem + ", so a window with " + what + " " + effect
                                 : "Minnow leaves out " + what + ": " + problem});
}

void Sharing::start_over() {
    reported_.clear();
    gpu_.forgive();
}

// WindowBuffers

namespace {

Damage everything(Size size) {
    return Damage({0, 0, size.width, size.height});
}

// More are only kept if a single frame needs them.
constexpr std::size_t most_shaders = 16;

std::vector<paint::Area> areas_of(const Damage &damage) {
    std::vector<paint::Area> result;
    for (const auto &area : damage.areas()) {
        result.push_back({area.x, area.y, area.width, area.height});
    }
    return result;
}

} // namespace

WindowBuffers::WindowBuffers(Sharing &sharing, Reason reason)
    : sharing_(sharing), reason_(std::move(reason)), use_(sharing.gpu().use(reason_)),
      memory_(wayland::shared_memory_buffers(sharing.connection())),
      on_lost_(sharing.gpu().on_lost.listen([this](const Error &) {
          let_go();
          mode_ = Mode::shared;
          if (showing_) {
              lost();
          }
      })),
      on_known_(sharing.on_known.listen([this] { tell_available(); })) {
    memory_->available = [this] { tell_available(); };
}

WindowBuffers::~WindowBuffers() {
    if (canvas_ != nullptr) {
        canvas_->cancel();
    }
}

void WindowBuffers::tell_available() const {
    if (available) {
        available();
    }
}

Result<const Shader *> WindowBuffers::shader(std::string_view source, std::string_view name) {
    const auto device = use_.device();
    if (canvas_ == nullptr || !device) {
        return failure("Shaders need the GPU");
    }
    auto found = std::ranges::find_if(shaders_, [&](const Compiled &compiled) {
        return compiled.source == source && compiled.name == name;
    });
    if (found == shaders_.end()) {
        shaders_.push_back(
            {std::string(source), std::string(name), (*device)->compile(source, name)});
        found = shaders_.end() - 1;
    }
    found->used = true;
    if (!found->shader) {
        return std::unexpected(found->shader.error());
    }
    return found->shader->get();
}

bool WindowBuffers::ready(Size size) {
    showing_ = true;
    if (mode_ == Mode::shared || mode_ == Mode::copied) {
        if (!sharing_.known()) {
            return false;
        }
        if (const auto device = use_.device(); !device) {
            go_on_without(device.error());
        } else if (sharing_.modifiers().empty()) {
            mode_ = Mode::copied;
        }
    }
    if (mode_ == Mode::shared && prepare(size)) {
        return true;
    }
    // prepare() may have given up on sharing.
    return (mode_ == Mode::copied || mode_ == Mode::cpu) && memory_->ready(size);
}

// Finds or makes a picture of this size. False if there is none yet.
bool WindowBuffers::prepare(Size size) {
    if (size != size_) {
        drop_pictures();
        size_ = size;
    }
    if (std::ranges::any_of(buffers_, &Buffer::usable)) {
        return true;
    }
    const auto asked = [](const auto &buffer) { return buffer->object == nullptr; };
    if (buffers_.size() < 2 && std::ranges::none_of(buffers_, asked)) {
        if (const auto added = add(size); !added) {
            use_copies(added.error());
        }
    }
    return false;
}

Result<void> WindowBuffers::add(Size size) {
    const auto device = use_.device();
    if (!device) {
        return std::unexpected(device.error());
    }
    auto picture = (*device)->create(size.width, size.height, argb8888, sharing_.modifiers());
    if (!picture) {
        return std::unexpected(std::move(picture.error()));
    }
    const auto buffer =
        std::make_shared<Buffer>(*this, std::move(*picture), nullptr, false, everything(size));
    auto offered = sharing_.offer(*buffer->picture, buffer, [&to = *buffer](auto object) {
        to.owner.agreed(to, std::move(object));
    });
    if (offered) {
        buffers_.push_back(buffer);
    }
    return offered;
}

void WindowBuffers::agreed(Buffer &buffer, Owned<wl_buffer> object) {
    if (object != nullptr) {
        static constexpr wl_buffer_listener listener{.release = Callback<released>::call};
        buffer.object = std::move(object);
        wl_buffer_add_listener(buffer.object.get(), &listener, &buffer);
    } else {
        use_copies(Error{"The compositor does not take pictures from the GPU"});
    }
    tell_available();
}

void WindowBuffers::released(Buffer &buffer) {
    WindowBuffers &self = buffer.owner;
    buffer.busy = false;
    std::erase_if(self.replaced_, [&](const auto &item) { return item.get() == &buffer; });
    self.tell_available();
}

Result<void> WindowBuffers::begin(Frame &frame) {
    canvas_ = nullptr;
    drawing_ = frame.size;
    if (mode_ == Mode::shared) {
        const auto begun = begin_shared(frame);
        if (begun) {
            return {};
        }
        go_on_without(begun.error());
        if (mode_ == Mode::lost) {
            return begun;
        }
        frame.repaint = everything(frame.size);
    }
    if (mode_ == Mode::cpu && by_gpu_) {
        // The picture still has what is left out from now on.
        frame.repaint = everything(frame.size);
    }
    if (auto begun = memory_->begin(frame); !begun || mode_ != Mode::copied) {
        return begun;
    }
    const auto begun = use_.device().and_then([&](Device *device) {
        canvas_ = &device->canvas();
        return canvas_->begin(
            paint::Pixels{frame.pixels, frame.size.width, frame.size.height, frame.stride},
            areas_of(frame.repaint));
    });
    if (begun) {
        frame.pixels = nullptr;
        return {};
    }
    canvas_ = nullptr;
    go_on_without(begun.error());
    frame.repaint = everything(frame.size);
    return mode_ == Mode::lost ? begun : Result<void>();
}

Result<void> WindowBuffers::begin_shared(Frame &frame) {
    const auto device = use_.device();
    const auto free = std::ranges::find_if(buffers_, &Buffer::usable);
    if (!device || frame.size != size_ || free == buffers_.end()) {
        return failure(device ? "There is no free picture" : device.error().message);
    }
    next_ = shown_ != nullptr && shown_->usable() ? shown_ : free->get();
    if (shown_ == nullptr) {
        frame.repaint = everything(size_);
    }
    Canvas &canvas = (*device)->canvas();
    if (auto begun = canvas.begin(*next_->picture, areas_of(frame.repaint)); !begun) {
        return begun;
    }
    if (shown_ != nullptr && next_ != shown_) {
        std::vector<paint::Area> behind = areas_of(next_->outdated);
        std::erase_if(behind, [&](const paint::Area &area) {
            return frame.repaint.contains({area.x, area.y, area.width, area.height});
        });
        canvas.copy(*shown_->picture, behind);
    }
    next_->outdated.clear();
    canvas_ = &canvas;
    return {};
}

void WindowBuffers::commit(wl_surface *surface, const Damage &damage) {
    // The CPU leaves out what only the GPU can draw, so more has changed than the owner
    // knows.
    const bool by_gpu = canvas_ != nullptr;
    const Damage changed = by_gpu == by_gpu_ ? damage : everything(drawing_);
    if (canvas_ != nullptr) {
        const auto ended = std::exchange(canvas_, nullptr)->end();
        // Most frames change something else, and compiling takes much longer than that.
        if (shaders_.size() > most_shaders) {
            std::erase_if(shaders_, [](const Compiled &compiled) { return !compiled.used; });
        }
        for (Compiled &compiled : shaders_) {
            compiled.used = false;
        }
        if (!ended) {
            go_on_without(ended.error());
            commit_nothing(surface);
            return;
        }
    }
    if (mode_ == Mode::shared) {
        commit_shared(surface, changed);
        memory_->clear();
    } else {
        memory_->commit(surface, changed);
    }
    by_gpu_ = by_gpu;
    replaced_.clear();
}

void WindowBuffers::commit_shared(wl_surface *surface, const Damage &changed) {
    wl_surface_attach(surface, next_->object.get(), 0, 0);
    for (const auto &area : changed.areas()) {
        wl_surface_damage_buffer(surface, area.x, area.y, area.width, area.height);
    }
    wl_surface_commit(surface);
    next_->busy = true;
    for (const auto &buffer : buffers_) {
        if (buffer.get() != next_) {
            buffer->outdated.add(changed);
        }
    }
    shown_ = std::exchange(next_, nullptr);
}

// The window has to show something, or the compositor never asks for the next frame.
void WindowBuffers::commit_nothing(wl_surface *surface) {
    Frame frame{.size = drawing_};
    if (memory_->begin(frame)) {
        for (int y = 0; y < frame.size.height; y++) {
            std::fill_n(frame.pixels + std::ptrdiff_t{y} * frame.stride, frame.size.width, 0);
        }
        memory_->commit(surface, everything(frame.size));
        replaced_.clear();
    } else {
        wl_surface_commit(surface);
    }
    if (mode_ != Mode::lost) {
        lost();
    }
}

void WindowBuffers::go_on_without(const Error &problem) {
    sharing_.gpu().check();
    if (!use_.device() && use_.active()) {
        mode_ = Mode::lost;
        return;
    }
    let_go();
    mode_ = Mode::cpu;
    sharing_.report(reason_, problem.message);
    sharing_.on_given_up.emit(problem);
}

void WindowBuffers::use_copies(const Error &problem) {
    drop_pictures();
    mode_ = Mode::copied;
    sharing_.report(reason_, problem.message, "is slower than it could be");
}

bool WindowBuffers::has_spare() const noexcept {
    return use_.active() || memory_->has_spare();
}

void WindowBuffers::trim() noexcept {
    memory_->trim();
    // Nobody would ask again for a picture that the compositor has yet to agree to.
    const bool waits =
        std::ranges::any_of(buffers_, [](const auto &buffer) { return buffer->object == nullptr; });
    if (!waits && (mode_ == Mode::shared || mode_ == Mode::copied)) {
        let_go();
    }
}

void WindowBuffers::clear() noexcept {
    let_go();
    replaced_.clear();
    memory_->clear();
    mode_ = Mode::shared;
    showing_ = false;
}

void WindowBuffers::let_go() noexcept {
    // The owner may hide the window while it paints, and go on drawing.
    if (canvas_ != nullptr) {
        std::exchange(canvas_, nullptr)->cancel();
    }
    shaders_.clear();
    drop_pictures();
    use_ = sharing_.gpu().use(reason_);
}

void WindowBuffers::drop_pictures() noexcept {
    for (auto &buffer : buffers_) {
        buffer->picture.reset();
        if (buffer->busy) {
            replaced_.push_back(std::move(buffer));
        }
    }
    buffers_.clear();
    shown_ = next_ = nullptr;
    size_ = {};
}

} // namespace minnow::gpu
