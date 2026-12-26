#include "wayland/clipboard.hpp"

#include "base/memory.hpp"
#include "wayland/internal.hpp"
#include "wayland/seat.hpp"

#include <algorithm>
#include <array>
#include <cerrno>
#include <csignal>
#include <fcntl.h>
#include <sys/epoll.h>
#include <unistd.h>

namespace minnow::wayland {
namespace {

using namespace std::chrono_literals;

// How long another program may leave us waiting.
constexpr auto patience = 5s;
constexpr std::size_t most_types = 64;
// Each paste that nobody reads holds a file descriptor until patience is over.
constexpr std::size_t most_pastes = 16;

// The best first.
constexpr std::array<const char *, 5> text_types{"text/plain;charset=utf-8", "UTF8_STRING",
                                                 "text/plain", "TEXT", "STRING"};

// Writes to a pipe. If nobody reads it, this fails instead of ending the program
// with SIGPIPE.
ssize_t write_quietly(int fd, std::string_view data) {
    sigset_t pipe, before;
    sigemptyset(&pipe);
    sigaddset(&pipe, SIGPIPE);
    pthread_sigmask(SIG_BLOCK, &pipe, &before);
    const auto written = write(fd, data.data(), data.size());
    const int error = errno;
    if (written < 0 && error == EPIPE && sigismember(&before, SIGPIPE) == 0) {
        constexpr timespec now{};
        sigtimedwait(&pipe, nullptr, &now);
    }
    pthread_sigmask(SIG_SETMASK, &before, nullptr);
    errno = error;
    return written;
}

} // namespace

struct Clipboard::Reading {
    Reading(Clipboard &owner, Read callback, std::size_t most)
        : done(std::move(callback)), limit(most), timeout(owner.connection_.loop(), [&owner, this] {
              owner.finish(fd ? failure("The program that owns the clipboard does not answer")
                              : failure("The clipboard does not have this kind of data"));
          }) {}
    ~Reading() {
        const auto size = data.capacity();
        std::string().swap(data); // really frees it
        return_memory(size);
    }

    Fd fd;
    Read done;
    std::size_t limit;
    Loop::Timer timeout;
    std::string data;
    Loop::Watch watch;
};

struct Clipboard::Sending {
    Sending(Clipboard &owner, Fd pipe)
        : owner(owner), fd(std::move(pipe)), content(owner.content_),
          timeout(owner.connection_.loop(), [this] { end(); }) {}

    void write() {
        const auto count = write_quietly(fd.get(), content.data.substr(sent));
        if (count < 0 && (errno == EAGAIN || errno == EINTR)) {
            return;
        }
        sent += static_cast<std::size_t>(std::max<ssize_t>(count, 0));
        if (count < 0 || sent == content.data.size()) {
            return end();
        }
        timeout.start(patience);
    }
    // Destroys this, which closes the pipe.
    void end() {
        std::erase_if(owner.sending_, [this](const auto &item) { return item.get() == this; });
    }

    Clipboard &owner;
    Fd fd;
    Content content;
    std::size_t sent = 0;
    Loop::Timer timeout;
    Loop::Watch watch;
};

struct Clipboard::Events {
    static void introduce(Clipboard &self, ext_data_control_offer_v1 *offer) {
        self.introduced_.reset(offer);
        self.introduced_types_.clear();
        ext_data_control_offer_v1_add_listener(offer, &Events::offer, &self);
    }
    static void type(Clipboard &self, const char *type) {
        if (self.introduced_types_.size() < most_types &&
            std::string_view(type).size() <= limits::name) {
            self.introduced_types_.emplace_back(type);
        }
    }
    static void selection(Clipboard &self, ext_data_control_offer_v1 *offer) {
        if (offer != nullptr && offer != self.introduced_.get()) {
            return;
        }
        self.offer_ = std::move(self.introduced_);
        self.types_ = std::move(self.introduced_types_);
        self.introduced_types_.clear();
        self.changed_();
    }
    // What was selected last with the mouse, which has its own clipboard.
    static void primary(Clipboard &self, ext_data_control_offer_v1 *offer) {
        if (offer == self.introduced_.get()) {
            self.introduced_.reset();
            self.introduced_types_.clear();
        }
    }
    static void finished(Clipboard &self) {
        self.device_.reset();
        self.introduced_.reset();
        self.offer_.reset();
        self.types_.clear();
        self.changed_();
    }

    static void send(Clipboard &self, const char *, std::int32_t fd) { self.send(Fd(fd)); }
    static void cancelled(Clipboard &self) { self.forget_content(); }

    static constexpr ext_data_control_device_v1_listener device{
        .data_offer = Callback<introduce>::call,
        .selection = Callback<selection>::call,
        .finished = Callback<finished>::call,
        .primary_selection = Callback<primary>::call,
    };
    static constexpr ext_data_control_offer_v1_listener offer{.offer = Callback<type>::call};
    static constexpr ext_data_control_source_v1_listener source{
        .send = Callback<send>::call,
        .cancelled = Callback<cancelled>::call,
    };
};

Clipboard::Clipboard(Connection &connection, std::function<void()> changed)
    : connection_(connection), changed_(std::move(changed)) {}

Clipboard::~Clipboard() = default;

Result<std::unique_ptr<Clipboard>> Clipboard::create(Connection &connection,
                                                     std::function<void()> changed) {
    auto &internal = connection.internal();
    auto *manager = internal.manager<ext_data_control_manager_v1>();
    if (manager == nullptr) {
        return internal.missing("The clipboard", Protocol::clipboard);
    }
    if (internal.seats.empty()) {
        return failure("The clipboard needs an input device");
    }
    std::unique_ptr<Clipboard> result(new Clipboard(connection, std::move(changed)));
    result->device_.reset(
        ext_data_control_manager_v1_get_data_device(manager, internal.seats.front()->object()));
    ext_data_control_device_v1_add_listener(result->device_.get(), &Events::device, result.get());
    return result;
}

std::string_view Clipboard::text_type() const noexcept {
    for (const std::string_view type : text_types) {
        if (std::ranges::contains(types_, type)) {
            return type;
        }
    }
    return {};
}

void Clipboard::read(const std::string &type, Read done, std::size_t limit) {
    reading_ = std::make_unique<Reading>(*this, std::move(done), limit);
    std::array<int, 2> ends{-1, -1};
    if (offer_ == nullptr || !std::ranges::contains(types_, type) ||
        pipe2(ends.data(), O_CLOEXEC | O_NONBLOCK) != 0) {
        reading_->timeout.start({});
        return;
    }
    reading_->fd.reset(ends[0]);
    const Fd theirs(ends[1]);
    auto watch = connection_.loop().watch(ends[0], EPOLLIN, [this](std::uint32_t) { receive(); });
    if (!watch) {
        reading_->fd.reset();
        reading_->timeout.start({});
        return;
    }
    reading_->watch = std::move(*watch);
    reading_->timeout.start(patience);
    // Other programs may not expect a pipe that refuses to block.
    fcntl(theirs.get(), F_SETFL, 0);
    ext_data_control_offer_v1_receive(offer_.get(), type.c_str(), theirs.get());
}

void Clipboard::cancel_read() noexcept {
    reading_.reset();
}

void Clipboard::receive() {
    std::array<char, 16384> part;
    const auto count = ::read(reading_->fd.get(), part.data(), part.size());
    if (count > 0) {
        reading_->data.append(part.data(), static_cast<std::size_t>(count));
        if (reading_->data.size() > reading_->limit) {
            finish(failure("There is too much data on the clipboard"));
        } else {
            reading_->timeout.start(patience);
        }
    } else if (count == 0) {
        finish(std::move(reading_->data));
    } else if (errno != EAGAIN && errno != EINTR) {
        finish(system_failure("Could not read the clipboard", errno));
    }
}

void Clipboard::finish(Result<std::string> data) {
    // The callback may read again or destroy this.
    const auto reading = std::move(reading_);
    const auto size = data ? data->size() : 0;
    reading->done(std::move(data));
    return_memory(size);
}

void Clipboard::write_text(std::shared_ptr<const std::string> text) {
    const std::string_view data = *text;
    write({{text_types.begin(), text_types.end()}, data, std::move(text)});
}

void Clipboard::write(Content content) {
    auto *manager = connection_.internal().manager<ext_data_control_manager_v1>();
    if (manager == nullptr || device_ == nullptr) {
        return;
    }
    Owned<ext_data_control_source_v1> source(
        ext_data_control_manager_v1_create_data_source(manager));
    ext_data_control_source_v1_add_listener(source.get(), &Events::source, this);
    for (const auto &type : content.types) {
        ext_data_control_source_v1_offer(source.get(), type.c_str());
    }
    ext_data_control_device_v1_set_selection(device_.get(), source.get());
    content_ = std::move(content);
    source_ = std::move(source);
}

void Clipboard::clear() {
    if (device_ != nullptr) {
        ext_data_control_device_v1_set_selection(device_.get(), nullptr);
        forget_content();
    }
}

void Clipboard::forget_content() noexcept {
    const auto size = content_.data.size();
    source_.reset();
    content_ = {};
    return_memory(size);
}

void Clipboard::send(Fd fd) {
    if (source_ == nullptr || sending_.size() >= most_pastes ||
        fcntl(fd.get(), F_SETFL, O_NONBLOCK) != 0) {
        return;
    }
    const int pipe = fd.get();
    auto sending = std::make_unique<Sending>(*this, std::move(fd));
    // A file or a full device cannot be watched. Nobody pastes into those.
    if (auto watch = connection_.loop().watch(
            pipe, EPOLLOUT, [target = sending.get()](std::uint32_t) { target->write(); })) {
        sending->watch = std::move(*watch);
        sending->timeout.start(patience);
        sending_.push_back(std::move(sending));
    }
}

} // namespace minnow::wayland
