#include "wayland/shared_memory.hpp"

#include "wayland/buffers.hpp"
#include "wayland/internal.hpp"

#include <algorithm>
#include <cerrno>
#include <cstring>
#include <fcntl.h>
#include <sys/mman.h>
#include <vector>

namespace minnow::wayland {
namespace {

// Memory that the compositor can see as well.
class Pixels {
  public:
    Pixels() noexcept = default;
    Pixels(Pixels &&other) noexcept
        : data_(std::exchange(other.data_, nullptr)), bytes_(other.bytes_),
          fd_(std::move(other.fd_)) {}
    Pixels &operator=(Pixels &&) = delete;
    ~Pixels() { free(); }
    void free() noexcept {
        if (data_ != nullptr) {
            munmap(std::exchange(data_, nullptr), bytes_);
        }
    }

    static Result<Pixels> create(std::size_t bytes) {
        constexpr std::string_view what = "Could not get memory for a window";
        Pixels result;
        result.fd_.reset(memfd_create("minnow-window", MFD_CLOEXEC | MFD_ALLOW_SEALING));
        if (!result.fd_) {
            return system_failure(std::string(what), errno);
        }
        if (ftruncate(result.fd_.get(), static_cast<off_t>(bytes)) != 0) {
            return system_failure(std::string(what), errno);
        }
        // The compositor can then trust that the memory stays there.
        fcntl(result.fd_.get(), F_ADD_SEALS, F_SEAL_SHRINK | F_SEAL_GROW | F_SEAL_SEAL);
        auto *data = mmap(nullptr, bytes, PROT_READ | PROT_WRITE, MAP_SHARED, result.fd_.get(), 0);
        if (data == MAP_FAILED) {
            return system_failure(std::string(what), errno);
        }
        result.data_ = data;
        result.bytes_ = bytes;
        return result;
    }

    std::uint32_t *data() const noexcept { return static_cast<std::uint32_t *>(data_); }

    // The compositor keeps its own access to the memory, so ours can end here.
    Owned<wl_buffer> share(wl_shm *shm, Size size, std::uint32_t format = WL_SHM_FORMAT_ARGB8888) {
        const Owned<wl_shm_pool> pool(wl_shm_create_pool(shm, fd_.get(), static_cast<int>(bytes_)));
        fd_.reset();
        return Owned<wl_buffer>(wl_shm_pool_create_buffer(pool.get(), 0, size.width, size.height,
                                                          size.width * 4, format));
    }

  private:
    void *data_ = nullptr;
    std::size_t bytes_ = 0;
    Fd fd_;
};

class SharedMemory final : public Buffers {
  public:
    explicit SharedMemory(Connection &connection) noexcept : connection_(connection) {}

    bool ready(Size size) const noexcept override {
        return size != size_ || buffers_.size() < 2 ||
               std::ranges::any_of(buffers_, [](const auto &buffer) { return !buffer->busy; });
    }

    Result<void> begin(Frame &frame) override {
        if (frame.size != size_) {
            // The compositor needs them until the commit. We do not.
            for (auto &buffer : buffers_) {
                buffer->pixels.free();
                replaced_.push_back(std::move(buffer));
            }
            buffers_.clear();
            shown_ = nullptr;
            size_ = frame.size;
        }
        if (shown_ != nullptr && !shown_->busy) {
            next_ = shown_;
        } else {
            const auto free =
                std::ranges::find_if(buffers_, [](const auto &buffer) { return !buffer->busy; });
            if (free != buffers_.end()) {
                next_ = free->get();
            } else if (auto added = add(); added) {
                next_ = *added;
            } else {
                return std::unexpected(std::move(added.error()));
            }
        }
        if (shown_ == nullptr) {
            frame.repaint = Damage({0, 0, size_.width, size_.height});
        } else if (next_ != shown_) {
            catch_up(frame.repaint);
        }
        next_->outdated.clear();
        frame.pixels = next_->pixels.data();
        frame.stride = size_.width;
        return {};
    }

    void commit(wl_surface *surface, const Damage &changed) override {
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
        replaced_.clear();
    }

    bool has_spare() const noexcept override { return buffers_.size() > 1; }

    void trim() noexcept override {
        std::erase_if(buffers_, [this](const auto &buffer) {
            return buffer.get() != shown_ && !buffer->busy;
        });
    }

    void clear() noexcept override {
        buffers_.clear();
        replaced_.clear();
        shown_ = next_ = nullptr;
        size_ = {};
    }

  private:
    struct Buffer {
        SharedMemory &owner;
        Pixels pixels;
        Owned<wl_buffer> object;
        bool busy = false; // the compositor may be reading it
        Damage outdated;   // differs from what is shown
    };

    Result<Buffer *> add() {
        auto pixels = Pixels::create(std::size_t{4} * static_cast<std::size_t>(size_.width) *
                                     static_cast<std::size_t>(size_.height));
        if (!pixels) {
            return std::unexpected(std::move(pixels.error()));
        }
        static constexpr wl_buffer_listener listener{.release = Callback<released>::call};
        auto buffer = std::make_unique<Buffer>(*this, std::move(*pixels), nullptr, false,
                                               Damage({0, 0, size_.width, size_.height}));
        buffer->object = buffer->pixels.share(connection_.internal().shm.get(), size_);
        wl_buffer_add_listener(buffer->object.get(), &listener, buffer.get());
        buffers_.push_back(std::move(buffer));
        return buffers_.back().get();
    }

    static void released(Buffer &buffer) {
        buffer.busy = false;
        // This may free the buffer.
        buffer.owner.available();
    }

    // Copies what has changed since this buffer was used from the one on screen,
    // except for what will be painted anyway. Copying is always cheaper than
    // painting, and the compositor only reads.
    void catch_up(const Damage &painted) {
        for (const auto &area : next_->outdated.areas()) {
            if (painted.contains(area)) {
                continue;
            }
            for (int y = area.y; y < area.y + area.height; ++y) {
                const auto offset = std::ptrdiff_t{y} * size_.width + area.x;
                std::copy_n(shown_->pixels.data() + offset, area.width,
                            next_->pixels.data() + offset);
            }
        }
    }

    Connection &connection_;
    Size size_;
    std::vector<std::unique_ptr<Buffer>> buffers_, replaced_;
    Buffer *shown_ = nullptr; // the last one committed
    Buffer *next_ = nullptr;  // being painted
};

class ReadableMemory final : public ReadableBuffer {
  public:
    ReadableMemory(Pixels pixels, wl_shm *shm, Size size, std::uint32_t format)
        : pixels_(std::move(pixels)), object_(pixels_.share(shm, size, format)) {}
    wl_buffer *object() const noexcept override { return object_.get(); }
    const std::uint32_t *pixels() const noexcept override { return pixels_.data(); }

  private:
    Pixels pixels_;
    Owned<wl_buffer> object_;
};

} // namespace

Result<std::unique_ptr<ReadableBuffer>> ReadableBuffer::create(Connection &connection, Size size,
                                                               std::uint32_t format) {
    auto memory = Pixels::create(std::size_t{4} * static_cast<std::size_t>(size.width) *
                                 static_cast<std::size_t>(size.height));
    if (!memory) {
        return std::unexpected(std::move(memory.error()));
    }
    return std::make_unique<ReadableMemory>(std::move(*memory), connection.internal().shm.get(),
                                            size, format);
}

std::unique_ptr<Buffers> shared_memory_buffers(Connection &connection) {
    return std::make_unique<SharedMemory>(connection);
}

Owned<wl_buffer> picture_buffer(Connection &connection, Size size, const std::uint32_t *pixels) {
    const auto count = static_cast<std::size_t>(size.width) * static_cast<std::size_t>(size.height);
    auto memory = Pixels::create(count * 4);
    if (!memory) {
        return nullptr;
    }
    std::copy_n(pixels, count, memory->data());
    return memory->share(connection.internal().shm.get(), size);
}

Owned<wl_buffer> solid_buffer(Connection &connection, std::uint32_t color) {
    if (auto *manager = connection.internal().manager<wp_single_pixel_buffer_manager_v1>()) {
        const auto channel = [color](int shift) { return ((color >> shift) & 0xff) * 0x01010101U; };
        return Owned<wl_buffer>(wp_single_pixel_buffer_manager_v1_create_u32_rgba_buffer(
            manager, channel(16), channel(8), channel(0), channel(24)));
    }
    return picture_buffer(connection, {1, 1}, &color);
}

} // namespace minnow::wayland
