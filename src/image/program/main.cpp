#include "base/fd.hpp"
#include "base/limits.hpp"
#include "image/program/decode.hpp"
#include "image/program/disk_cache.hpp"
#include "image/program/icon_theme.hpp"
#include "image/program/sandbox.hpp"
#include "image/protocol.hpp"

#include <algorithm>
#include <array>
#include <cerrno>
#include <chrono>
#include <csignal>
#include <cstdio>
#include <cstring>
#include <deque>
#include <fcntl.h>
#include <list>
#include <memory>
#include <poll.h>
#include <string>
#include <sys/mman.h>
#include <sys/pidfd.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>
#include <vector>

// Reads requests from the shell and starts one process for each file that has
// to be decoded. That process can do little besides computing, so a broken or
// hostile file harms nothing but itself.
namespace minnow::image {
namespace {

using Clock = std::chrono::steady_clock;
using namespace std::chrono_literals;

constexpr int shell = STDIN_FILENO;
constexpr std::size_t process_limit = 4;
// The limit on processor time usually comes first. This one is for a disk that
// does not respond.
constexpr auto time_limit = 10s;
// Larger pictures are not icons, and would push many icons out.
constexpr std::size_t cached_bytes = std::size_t{256} << 10;

struct Request {
    wire::Request wire;
    std::string source, theme, folder;
    Fd file; // instead of a source
};

// What a decoding process reports, in memory it shares with this one.
struct Outcome {
    bool done;
    bool follows_color;
    std::int32_t width, height, natural_width, natural_height;
    std::array<char, wire::message_limit> message;
};

struct Unmap {
    void operator()(Outcome *outcome) const { munmap(outcome, sizeof(*outcome)); }
};

struct Job {
    std::uint32_t id = 0;
    std::uint8_t flags = 0;
    // Under which to keep the result, and what to add if the color matters.
    // Empty if it is not kept.
    std::string key, color;
    pid_t pid = 0;
    Fd pidfd;
    Fd pixels;
    std::unique_ptr<Outcome, Unmap> outcome;
    Clock::time_point deadline;
};

void reply(const wire::Reply &reply, std::string_view message = {}, int fd = -1) {
    const std::array<iovec, 2> data{
        {{.iov_base = const_cast<wire::Reply *>(&reply), .iov_len = sizeof(reply)},
         {.iov_base = const_cast<char *>(message.data()),
          .iov_len = std::min(message.size(), wire::message_limit)}}};
    alignas(cmsghdr) std::array<char, CMSG_SPACE(sizeof(int))> control{};
    msghdr header{};
    header.msg_iov = const_cast<iovec *>(data.data());
    header.msg_iovlen = data.size();
    if (fd >= 0) {
        header.msg_control = control.data();
        header.msg_controllen = control.size();
        auto *part = CMSG_FIRSTHDR(&header);
        part->cmsg_level = SOL_SOCKET;
        part->cmsg_type = SCM_RIGHTS;
        part->cmsg_len = CMSG_LEN(sizeof(int));
        std::memcpy(CMSG_DATA(part), &fd, sizeof(fd));
    }
    // If the shell is gone, the next read says so.
    static_cast<void>(sendmsg(shell, &header, MSG_NOSIGNAL));
}

void fail(std::uint32_t id, std::string_view message) {
    reply({.id = id, .status = wire::Status::failed}, message);
}

Fd memory_file() {
    return Fd(memfd_create("minnow-image", MFD_CLOEXEC | MFD_ALLOW_SEALING));
}

bool seal(int fd) {
    return fcntl(fd, F_ADD_SEALS, F_SEAL_SHRINK | F_SEAL_GROW | F_SEAL_WRITE | F_SEAL_SEAL) == 0;
}

bool write_all(int fd, std::span<const std::byte> data) {
    while (!data.empty()) {
        const auto size = write(fd, data.data(), data.size());
        if (size <= 0) {
            return false;
        }
        data = data.subspan(static_cast<std::size_t>(size));
    }
    return true;
}

// Runs in its own process, with the file as 0 and the memory for the pixels as 1.
Result<void> decode_into(Outcome &outcome, std::size_t size, const Target &target,
                         std::optional<std::uint32_t> color) {
    std::vector<std::byte> file(size);
    std::size_t have = 0;
    while (have < size) {
        const auto got = read(STDIN_FILENO, file.data() + have, size - have);
        if (got < 0) {
            return system_failure("Could not read it", errno);
        }
        if (got == 0) {
            break;
        }
        have += static_cast<std::size_t>(got);
    }
    file.resize(have);
    auto decoded = decode(file, target, color);
    if (!decoded) {
        return std::unexpected(std::move(decoded.error()));
    }
    if (!write_all(STDOUT_FILENO, decoded->pixels.as_bytes())) {
        return system_failure("Could not hand over the picture", errno);
    }
    outcome.width = decoded->pixels.width();
    outcome.height = decoded->pixels.height();
    outcome.natural_width = decoded->natural_width;
    outcome.natural_height = decoded->natural_height;
    outcome.follows_color = decoded->follows_color;
    return {};
}

bool is_symbolic(std::string_view path) {
    path = path.substr(path.rfind('/') + 1);
    return path.substr(0, path.rfind('.')).ends_with("-symbolic");
}

class Service {
  public:
    Service() : null_(open("/dev/null", O_RDWR | O_CLOEXEC)) {
        restrict_files({{"/"}, {cache_.folder(), true}});
    }

    int run() {
        while (receive()) {
            while (jobs_.size() < process_limit && !waiting_.empty()) {
                auto request = std::move(waiting_.front());
                waiting_.pop_front();
                begin(std::move(request));
            }
            if (jobs_.empty()) {
                // By the next request, icons may have been installed.
                themes_.reset();
            }
            wait();
        }
        for (const auto &job : jobs_) {
            kill(job.pid, SIGKILL);
        }
        // Whatever happens to the disk, this process does not stay.
        alarm(10);
        cache_.clean();
        return 0;
    }

  private:
    // False once the shell is gone.
    bool receive() {
        for (;;) {
            std::array<char, wire::request_limit> buffer;
            alignas(cmsghdr) std::array<char, CMSG_SPACE(sizeof(int))> control;
            iovec data{.iov_base = buffer.data(), .iov_len = buffer.size()};
            msghdr message{};
            message.msg_iov = &data;
            message.msg_iovlen = 1;
            message.msg_control = control.data();
            message.msg_controllen = control.size();
            const auto size = recvmsg(shell, &message, MSG_DONTWAIT | MSG_CMSG_CLOEXEC);
            if (size < 0 && (errno == EAGAIN || errno == EINTR)) {
                return true;
            }
            Request request;
            if (size > 0) {
                for (auto *part = CMSG_FIRSTHDR(&message); part != nullptr;
                     part = CMSG_NXTHDR(&message, part)) {
                    if (part->cmsg_level == SOL_SOCKET && part->cmsg_type == SCM_RIGHTS) {
                        int fd = -1;
                        std::memcpy(&fd, CMSG_DATA(part), sizeof(fd));
                        request.file.reset(fd);
                    }
                }
            }
            if (size < static_cast<ssize_t>(sizeof(request.wire))) {
                return false;
            }
            auto &wire = request.wire;
            std::memcpy(&wire, buffer.data(), sizeof(wire));
            std::string_view texts(buffer.data() + sizeof(wire),
                                   static_cast<std::size_t>(size) - sizeof(wire));
            if (wire.version != wire::version || texts.size() != std::size_t{wire.source_size} +
                                                                     wire.theme_size +
                                                                     wire.folder_size) {
                // The shell understands this much of any version.
                reply({.id = wire.id});
                return false;
            }
            const auto take = [&texts](std::size_t length) {
                std::string part(texts.substr(0, length));
                texts.remove_prefix(length);
                return part;
            };
            request.source = take(wire.source_size);
            request.theme = take(wire.theme_size);
            request.folder = take(wire.folder_size);
            waiting_.push_back(std::move(request));
        }
    }

    void wait() {
        std::vector<pollfd> watched{{.fd = shell, .events = POLLIN, .revents = 0}};
        auto next = Clock::time_point::max();
        for (const auto &job : jobs_) {
            watched.push_back({.fd = job.pidfd.get(), .events = POLLIN, .revents = 0});
            next = std::min(next, job.deadline);
        }
        int timeout = -1;
        if (!jobs_.empty()) {
            const auto left = std::chrono::ceil<std::chrono::milliseconds>(next - Clock::now());
            timeout = static_cast<int>(std::max(left, 0ms).count());
        }
        if (poll(watched.data(), watched.size(), timeout) < 0) {
            return;
        }
        std::size_t index = 0;
        const auto now = Clock::now();
        std::erase_if(jobs_, [&](Job &job) {
            const bool ended = watched[++index].revents != 0;
            if (!ended && now < job.deadline) {
                return false;
            }
            if (!ended) {
                kill(job.pid, SIGKILL);
            }
            finish(job);
            return true;
        });
    }

    void begin(Request request) {
        const auto &wire = request.wire;
        const bool attached = (wire.flags & wire::Request::attached) != 0;
        const bool by_name = !attached && !request.source.starts_with('/');
        auto path = request.source;
        if (by_name) {
            if (!themes_) {
                themes_ = std::make_unique<IconThemes>(IconThemes::from_environment());
            }
            auto found =
                themes_->find({.name = request.source,
                               .theme = request.theme,
                               .size = wire.width,
                               .scale = wire.scale,
                               .folder = request.folder,
                               .generic = (wire.flags & wire::Request::generic_names) != 0});
            if (!found) {
                reply({.id = wire.id, .status = wire::Status::missing});
                return;
            }
            path = std::move(*found);
        }
        // Without waiting for the other end of a pipe that has the name of a picture.
        const Fd file = attached
                            ? std::move(request.file)
                            : Fd(open(path.c_str(), O_RDONLY | O_CLOEXEC | O_NONBLOCK | O_NOCTTY));
        struct stat info;
        if (!file || fstat(file.get(), &info) != 0) {
            if (errno == ENOENT) {
                reply({.id = wire.id, .status = wire::Status::missing});
            } else {
                fail(wire.id, std::strerror(errno));
            }
            return;
        }
        if (!S_ISREG(info.st_mode)) {
            fail(wire.id, "It is not a file");
            return;
        }
        if (static_cast<std::size_t>(info.st_size) > limits::image_file) {
            fail(wire.id, "The file is too large");
            return;
        }
        std::array<std::byte, detect_bytes> start;
        const auto started = std::max<ssize_t>(pread(file.get(), start.data(), start.size(), 0), 0);
        const auto format = detect(std::span(start).first(static_cast<std::size_t>(started)));

        const Target target{.width = to_pixels(wire.width, wire.scale),
                            .height = to_pixels(wire.height, wire.scale),
                            .fit = wire.fit,
                            .scale = wire.scale};
        Job job;
        job.id = wire.id;
        job.flags = is_symbolic(path) ? wire::Reply::symbolic : std::uint8_t{0};
        std::optional<std::uint32_t> color;
        if ((wire.flags & wire::Request::with_color) != 0 && job.flags == 0) {
            color = wire.color;
        }
        if (!attached && wire.fit == Fit::icon &&
            (format == Format::svg || info.st_size > ssize_t{16} << 10)) {
            // Small bitmaps decode as quickly as a cached file loads.
            job.key = path + '\0' + std::to_string(info.st_mtim.tv_sec) + '.' +
                      std::to_string(info.st_mtim.tv_nsec) + ' ' + std::to_string(info.st_size) +
                      ' ' + std::to_string(info.st_ino) + ' ' + std::to_string(target.width);
            job.color = color ? ' ' + std::to_string(*color) : "";
            if (send_cached(job)) {
                return;
            }
        }
        if (format == Format::svg) {
            if (auto ready = load_svg(); !ready) {
                fail(wire.id, ready.error().message);
                return;
            }
        }
        start_decoder(std::move(job), file, static_cast<std::size_t>(info.st_size), target, color);
    }

    bool send_cached(const Job &job) {
        auto picture = cache_.load(job.key + job.color);
        if (!picture && !job.color.empty()) {
            picture = cache_.load(job.key);
            if (picture && (picture->flags & wire::Reply::follows_color) != 0) {
                return false;
            }
        }
        if (!picture) {
            return false;
        }
        const Fd memory = memory_file();
        if (!memory || !write_all(memory.get(), picture->pixels.as_bytes()) ||
            !seal(memory.get())) {
            return false;
        }
        reply({.id = job.id,
               .width = picture->pixels.width(),
               .height = picture->pixels.height(),
               .natural_width = picture->natural_width,
               .natural_height = picture->natural_height,
               .status = wire::Status::ready,
               .flags = picture->flags},
              {}, memory.get());
        return true;
    }

    void start_decoder(Job job, const Fd &file, std::size_t size, const Target &target,
                       std::optional<std::uint32_t> color) {
        job.pixels = memory_file();
        void *shared = mmap(nullptr, sizeof(Outcome), PROT_READ | PROT_WRITE,
                            MAP_SHARED | MAP_ANONYMOUS, -1, 0);
        if (!job.pixels || shared == MAP_FAILED) {
            fail(job.id, std::strerror(errno));
            return;
        }
        job.outcome.reset(new (shared) Outcome{});
        job.pid = fork();
        if (job.pid == 0) {
            dup2(file.get(), STDIN_FILENO);
            dup2(job.pixels.get(), STDOUT_FILENO);
            dup2(null_.get(), STDERR_FILENO);
            confine_decoder();
            auto &outcome = *job.outcome;
            if (auto done = decode_into(outcome, size, target, color); !done) {
                const auto &message = done.error().message;
                std::memcpy(outcome.message.data(), message.data(),
                            std::min(message.size(), outcome.message.size()));
            }
            outcome.done = true;
            _exit(0);
        }
        if (job.pid < 0) {
            fail(job.id, std::strerror(errno));
            return;
        }
        job.pidfd.reset(pidfd_open(job.pid, 0));
        job.deadline = Clock::now() + time_limit;
        jobs_.push_back(std::move(job));
    }

    // Checks everything again, because the file may have taken over the process.
    void finish(const Job &job) {
        int status = 0;
        waitpid(job.pid, &status, 0);
        const auto &outcome = *job.outcome;
        if (!WIFEXITED(status) || WEXITSTATUS(status) != 0 || !outcome.done) {
            const bool endless =
                WIFSIGNALED(status) && (WTERMSIG(status) == SIGXCPU || WTERMSIG(status) == SIGKILL);
            fail(job.id, endless ? "It takes too long to draw" : "The decoder crashed");
            return;
        }
        if (outcome.message[0] != '\0') {
            std::string message(outcome.message.data(),
                                strnlen(outcome.message.data(), outcome.message.size()));
            std::ranges::replace_if(
                message, [](char letter) { return letter < ' ' || letter > '~'; }, ' ');
            message.erase(message.find_last_not_of(' ') + 1);
            fail(job.id, message);
            return;
        }
        struct stat info;
        if (!size_allowed(outcome.width, outcome.height) || !seal(job.pixels.get()) ||
            fstat(job.pixels.get(), &info) != 0 ||
            info.st_size != std::int64_t{outcome.width} * outcome.height * 4) {
            fail(job.id, "The decoder returned nonsense");
            return;
        }
        // Symbolic icons get their color from a tint.
        const auto flags =
            outcome.follows_color && job.flags == 0 ? wire::Reply::follows_color : job.flags;
        reply({.id = job.id,
               .width = outcome.width,
               .height = outcome.height,
               .natural_width = std::max(outcome.natural_width, 0),
               .natural_height = std::max(outcome.natural_height, 0),
               .status = wire::Status::ready,
               .flags = flags},
              {}, job.pixels.get());
        if (!job.key.empty() && static_cast<std::size_t>(info.st_size) <= cached_bytes) {
            if (auto pixels =
                    Pixels::from_memory_file(job.pixels.get(), outcome.width, outcome.height)) {
                cache_.store(flags == wire::Reply::follows_color ? job.key + job.color : job.key,
                             {.pixels = std::move(*pixels),
                              .natural_width = outcome.natural_width,
                              .natural_height = outcome.natural_height,
                              .flags = flags});
            }
        }
    }

    DiskCache cache_{DiskCache::default_folder()};
    Fd null_;
    std::unique_ptr<IconThemes> themes_;
    std::deque<Request> waiting_;
    std::list<Job> jobs_;
};

} // namespace
} // namespace minnow::image

int main() {
    int type = 0;
    socklen_t size = sizeof(type);
    if (getsockopt(STDIN_FILENO, SOL_SOCKET, SO_TYPE, &type, &size) != 0 ||
        type != SOCK_SEQPACKET) {
        std::fputs("minnow-image draws icons and pictures for minnow, which starts it by itself.\n",
                   stderr);
        return 2;
    }
    close_range(3, ~0U, 0);
    return minnow::image::Service().run();
}
