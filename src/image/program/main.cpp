#include "base/fd.hpp"
#include "base/limits.hpp"
#include "base/pidfd.hpp"
#include "image/known.hpp"
#include "image/program/decode.hpp"
#include "image/program/disk_cache.hpp"
#include "image/program/drive.hpp"
#include "image/program/icon_theme.hpp"
#include "image/program/sandbox.hpp"
#include "image/program/turn.hpp"
#include "image/protocol.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <cerrno>
#include <chrono>
#include <csignal>
#include <cstdio>
#include <cstring>
#include <deque>
#include <fcntl.h>
#include <functional>
#include <list>
#include <memory>
#include <optional>
#include <poll.h>
#include <span>
#include <string>
#include <sys/eventfd.h>
#include <sys/mman.h>
#include <sys/prctl.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>
#include <utility>
#include <vector>

// Reads requests from the shell and starts one process for each picture. That
// process opens and reads the file, because a dead network drive could make it
// wait forever. From then on it can do little besides computing, so a broken or
// hostile file harms nothing but itself.
namespace minnow::image {
namespace {

using Clock = std::chrono::steady_clock;
using namespace std::chrono_literals;

constexpr int shell = STDIN_FILENO;
// How many may work at the same time with a small share of memory and time. If
// that is not enough for a picture, it gets the full share later, when no other
// has it. So a few hostile files neither fill the memory nor hold up the rest.
constexpr std::size_t small_limit = 3;
constexpr std::size_t full_limit = 1;
// Those that still wait for their file after this time lose their turn, and get
// a new one when they have it.
constexpr auto prompt = 100ms;
// So many wait for a turn that only the smallest files stay in memory until then.
// The others are read twice, which costs little, because the kernel keeps them.
constexpr std::size_t kept_file = std::size_t{256} << 10;
// How many may wait for files from the same drive. The others only start when one
// of them has its file, because a process that waits for a dead drive stays, even
// if it is stopped. A few more get through when they start at the same moment.
constexpr std::size_t drive_limit = 8;
constexpr std::size_t job_limit = 64;
// Of so many that wait for the full share, the shell learns that they do, and
// sends others. Each may have brought an open file, so there is an end to it.
constexpr std::size_t large_limit = 512;
// The limit on processor time usually comes first. This one is for a disk that
// does not respond.
constexpr auto time_limit = 10s;
// A process that has not ended this long after it was stopped waits for a drive
// that may be gone.
constexpr auto stop_limit = 1s;
// Larger pictures are not icons, and would push many icons out.
constexpr std::size_t cached_bytes = std::size_t{256} << 10;

struct Request {
    wire::Request wire;
    std::string source, theme, folder;
    Fd file; // instead of a source
    // The version of the file that the shell has.
    std::optional<wire::Stamp> known;
    // What the icon theme has for the source, unless the process of the picture
    // has to search for it. Another folder came with it, or a drive may be slow.
    std::string found;
    // librsvg was loaded for it.
    bool again = false;
    Share share = Share::small;
    // The one it waits for, once that is known. See approach().
    std::uint32_t drive = 0;
    Clock::time_point held_since;
    // The shell knows that this one takes longer.
    bool told = false;

    bool attached() const { return (wire.flags & wire::Request::attached) != 0; }
    bool by_name() const { return !attached() && !source.starts_with('/'); }
    Target target() const {
        return {.width = to_pixels(wire.width, wire.scale),
                .height = to_pixels(wire.height, wire.scale),
                .fit = wire.fit,
                .scale = wire.scale};
    }
};

enum class End : std::uint8_t {
    // It crashed or was stopped.
    none,
    ready,
    // Ready, and already in the cache on the disk.
    cached,
    missing,
    // The message says why.
    failed,
    // Loading librsvg is worth it only once, in the main process.
    needs_svg,
    // The shell has this version of the file.
    unchanged,
    // Too many wait for its drive already.
    held,
};

// How far the process of a picture is, in memory it shares with this one. It
// gives that up before it decodes, so a file that takes it over cannot change
// anything here.
struct Progress {
    // It asks for its turn when it has seen the whole file.
    Turn turn;
    // The last drive it had to do with.
    std::atomic<std::uint32_t> drive;
};

// What a decoding process reports, also in shared memory.
struct Outcome {
    std::atomic<End> end;
    std::uint8_t flags;
    std::int32_t width, height, natural_width, natural_height;
    wire::Stamp stamp;
    // Which version of which file it was, for the cache. Empty if it is not to be kept.
    std::array<char, 2 * wire::path_limit> version;
    std::array<char, wire::message_limit> message;
};

struct Unmap {
    template <typename Type> void operator()(Type *shared) const {
        munmap(shared, sizeof(*shared));
    }
};
template <typename Type> using Shared = std::unique_ptr<Type, Unmap>;

// Null if there is no memory left.
template <typename Type> Shared<Type> share() {
    void *memory =
        mmap(nullptr, sizeof(Type), PROT_READ | PROT_WRITE, MAP_SHARED | MAP_ANONYMOUS, -1, 0);
    return Shared<Type>(memory == MAP_FAILED ? nullptr : new (memory) Type{});
}

struct Job {
    Request request;
    pid_t pid = 0;
    Fd pidfd;
    Fd pixels;
    Shared<Progress> progress;
    Shared<Outcome> outcome;
    Clock::time_point started;
    // Whether it may decode, or could start to at any moment.
    bool has_turn = true;
    // The shell has its answer, but the process has not ended yet.
    bool given_up = false;
    // Counted as a sign of life from its drive.
    bool noticed = false;

    bool has_file() const { return progress->turn.wanted() || progress->turn.used(); }
    std::uint32_t drive() const {
        const auto drive = progress->drive.load();
        return drive != 0 ? drive : request.drive;
    }
    bool waits_for_turn() const { return !has_turn && !given_up && progress->turn.wanted(); }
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

void fail(std::uint32_t id, std::string_view message, const wire::Stamp &stamp = {}) {
    reply({.id = id, .stamp = stamp, .status = wire::Status::failed}, message);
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

bool is_symbolic(std::string_view path) {
    path = path.substr(path.rfind('/') + 1);
    return path.substr(0, path.rfind('.')).ends_with("-symbolic");
}

// Where the cache keeps a picture. What a decoding process says is only the last
// part, so it can never replace the picture of another request.
std::string cache_key(const Request &request, std::string_view version) {
    std::string key = request.source;
    key += '\0';
    key += request.theme;
    key += '\0';
    key += request.folder;
    key += '\0';
    key += std::to_string(request.target().width);
    key += '\0';
    key += version;
    return key;
}

std::string color_key(std::uint32_t color) {
    return ' ' + std::to_string(color);
}

// Which version of which file it is.
std::string version_of(const std::string &path, const wire::Stamp &stamp) {
    return path + '\n' + std::to_string(stamp.seconds) + '.' + std::to_string(stamp.nanoseconds) +
           ' ' + std::to_string(stamp.size) + ' ' + std::to_string(stamp.inode);
}

// Symbolic icons get their color from a tint.
std::optional<std::uint32_t> color_for(const Request &request, std::string_view path) {
    if ((request.wire.flags & wire::Request::with_color) == 0 || is_symbolic(path)) {
        return {};
    }
    return request.wire.color;
}

std::optional<DiskCache::Picture> load_drawn(const DiskCache &cache, const Request &request,
                                             std::string_view version,
                                             std::optional<std::uint32_t> color, bool wait) {
    const auto key = cache_key(request, version);
    auto picture = cache.load(color ? key + color_key(*color) : key, wait);
    if (!picture && color) {
        picture = cache.load(key, wait);
        if (picture && (picture->flags & wire::Reply::follows_color) != 0) {
            picture.reset();
        }
    }
    return picture;
}

Result<std::string> read_all(int fd, std::size_t size) {
    std::string file;
    int error = 0;
    // Leaves the memory alone until something arrives, which may take a while.
    file.resize_and_overwrite(size, [fd, &error](char *data, std::size_t size) {
        std::size_t have = 0;
        while (have < size) {
            const auto got = pread(fd, data + have, size - have, static_cast<off_t>(have));
            error = got < 0 ? errno : 0;
            if (got <= 0) {
                break;
            }
            have += static_cast<std::size_t>(got);
        }
        return have;
    });
    if (error != 0) {
        return system_failure("Could not read it", error);
    }
    return file;
}

// Makes sure that the kernel has the file, without keeping it.
Result<void> look_through(int fd) {
    std::array<char, std::size_t{64} << 10> part;
    off_t have = 0;
    for (;;) {
        const auto got = pread(fd, part.data(), part.size(), have);
        if (got < 0) {
            return system_failure("Could not read it", errno);
        }
        if (got == 0) {
            return {};
        }
        have += got;
    }
}

// Everything that happens in a process of its own, with the memory for the
// pixels as 1. `slow_places` are the folders of the themes that are on other drives.
// `enter` says whether it may use a drive, and `take_turn` returns when it may
// decode. Returns how it ended, or an error for the user.
Result<End> make_picture(const Request &request, IconThemes *themes,
                         std::span<const std::string> slow_places, const DiskCache &cache,
                         bool svg_loaded, const std::function<bool(std::uint32_t)> &enter,
                         const std::function<void()> &take_turn, Outcome &outcome) {
    const auto &wire = request.wire;
    const auto target = request.target();
    auto path = request.by_name() ? request.found : request.source;
    if (request.by_name() && path.empty()) {
        if (!request.folder.empty() && !approach(request.folder + "/index.theme", enter)) {
            return End::held;
        }
        // Only these, because the search counts for the drive that comes last.
        for (const auto &place : slow_places) {
            if (!approach(place, enter)) {
                return End::held;
            }
        }
        auto found = themes->find({.name = request.source,
                                   .theme = request.theme,
                                   .size = wire.width,
                                   .scale = wire.scale,
                                   .folder = request.folder,
                                   .generic = (wire.flags & wire::Request::generic_names) != 0});
        if (!found) {
            return End::missing;
        }
        path = std::move(*found);
    }
    Fd opened;
    if (!request.attached()) {
        if (!approach(path, enter)) {
            return End::held;
        }
        // Without waiting for the other end of a pipe that has the name of a picture.
        opened.reset(open(path.c_str(), O_RDONLY | O_CLOEXEC | O_NONBLOCK | O_NOCTTY));
    }
    const int file = request.attached() ? request.file.get() : opened.get();
    struct stat info;
    const auto note = [&] {
        outcome.stamp = {.seconds = info.st_mtim.tv_sec,
                         .size = static_cast<std::uint64_t>(info.st_size),
                         .inode = info.st_ino,
                         .nanoseconds = static_cast<std::uint32_t>(info.st_mtim.tv_nsec)};
    };
    if (file < 0 || fstat(file, &info) != 0) {
        const int error = errno;
        if (error == ENOENT) {
            return End::missing;
        }
        // Then it is known which version may not be read.
        if (error == EACCES && stat(path.c_str(), &info) == 0) {
            note();
            // The shell may still show what it has of this version.
            if (request.known == outcome.stamp) {
                return End::unchanged;
            }
        }
        return failure(std::strerror(error));
    }
    note();
    if (request.known == outcome.stamp) {
        return End::unchanged;
    }
    if (!S_ISREG(info.st_mode)) {
        return failure("It is not a file");
    }
    if (static_cast<std::size_t>(info.st_size) > limits::image_file) {
        return failure("The file is too large");
    }
    std::array<std::byte, detect_bytes> start;
    const auto started = std::max<ssize_t>(pread(file, start.data(), start.size(), 0), 0);
    const bool svg =
        detect(std::span(start).first(static_cast<std::size_t>(started))) == Format::svg;

    // Symbolic icons get their color from a tint.
    outcome.flags = is_symbolic(path) ? wire::Reply::symbolic : std::uint8_t{0};
    const auto color = color_for(request, path);
    // Small bitmaps decode as quickly as a cached file loads.
    if (!request.attached() && wire.fit == Fit::icon && (svg || info.st_size > ssize_t{16} << 10)) {
        const auto version = version_of(path, outcome.stamp);
        if (version.size() < outcome.version.size()) {
            std::ranges::copy(version, outcome.version.begin());
        }
        const auto picture = load_drawn(cache, request, version, color, true);
        if (picture && write_all(STDOUT_FILENO, picture->pixels.as_bytes())) {
            outcome.width = picture->pixels.width();
            outcome.height = picture->pixels.height();
            outcome.natural_width = picture->natural_width;
            outcome.natural_height = picture->natural_height;
            outcome.flags = picture->flags;
            return End::cached;
        }
    }
    if (svg && !svg_loaded) {
        return End::needs_svg;
    }
    const auto size = static_cast<std::size_t>(info.st_size);
    Result<std::string> content;
    if (size <= kept_file) {
        content = read_all(file, size);
    } else if (auto seen = look_through(file); !seen) {
        content = std::unexpected(std::move(seen.error()));
    }
    if (content) {
        take_turn();
        if (size > kept_file) {
            content = read_all(file, size);
        }
    }
    if (!content) {
        return std::unexpected(std::move(content.error()));
    }

    // The file comes from a stranger, and this is the first look at what is in it.
    confine_decoder(request.share);
    auto decoded = decode(std::as_bytes(std::span(*content)), target, color);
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
    if (decoded->follows_color && outcome.flags == 0) {
        outcome.flags = wire::Reply::follows_color;
    }
    return End::ready;
}

// The main process reads and writes there itself, so it does without a cache if
// it would have to wait for a network drive.
std::string cache_folder() {
    auto folder = DiskCache::default_folder();
    return not_on_local_disks({folder}).empty() ? folder : std::string();
}

class Service {
  public:
    Service()
        : null_(open("/dev/null", O_RDWR | O_CLOEXEC)),
          wake_(eventfd(0, EFD_CLOEXEC | EFD_NONBLOCK)) {
        restrict_files({{"/"}, {cache_.folder(), true}});
    }

    int run() {
        while (receive()) {
            if (staying_ && std::ranges::none_of(jobs_, &Job::given_up)) {
                staying_ = false;
                reply({.id = 0, .status = wire::Status::leave});
            }
            give_turns();
            give_up_held();
            start_next();
            if (std::ranges::all_of(jobs_, &Job::given_up) && held_.empty() && large_.empty()) {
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
            const std::size_t stamp_size =
                (wire.flags & wire::Request::known) != 0 ? sizeof(wire::Stamp) : 0;
            if (wire.version != wire::version ||
                texts.size() != std::size_t{wire.source_size} + wire.theme_size + wire.folder_size +
                                    stamp_size) {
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
            if (stamp_size != 0) {
                std::memcpy(&request.known.emplace(), texts.data(), stamp_size);
            }
            waiting_.push_back(std::move(request));
        }
    }

    std::size_t turns(Share share) const {
        return static_cast<std::size_t>(std::ranges::count_if(
            jobs_, [share](const Job &job) { return job.has_turn && job.request.share == share; }));
    }

    bool turn_left(Share share) const {
        return turns(share) < (share == Share::small ? small_limit : full_limit);
    }

    void give_turns() {
        for (auto &job : jobs_) {
            if (job.waits_for_turn() && turn_left(job.request.share)) {
                job.has_turn = true;
                job.started = Clock::now();
                job.progress->turn.give();
            }
        }
    }

    std::size_t waiting_for(std::uint32_t drive) const {
        return static_cast<std::size_t>(std::ranges::count_if(
            jobs_, [drive](const Job &job) { return job.drive() == drive && !job.has_file(); }));
    }

    void saw_life(std::uint32_t drive) {
        const auto now = Clock::now();
        const auto known = std::ranges::find(alive_, drive, &Alive::drive);
        if (known != alive_.end()) {
            known->when = now;
        } else {
            alive_.push_back({drive, now});
        }
    }

    // As long as a drive delivers one file after the other, there is hope.
    Clock::time_point deadline(const Request &held) const {
        const auto known = std::ranges::find(alive_, held.drive, &Alive::drive);
        return time_limit +
               (known != alive_.end() ? std::max(held.held_since, known->when) : held.held_since);
    }

    // Whether everybody who waits for it has done so in vain, and cannot be stopped.
    bool dead(std::uint32_t drive, Clock::time_point now) const {
        return waiting_for(drive) >= drive_limit && std::ranges::all_of(jobs_, [=](const Job &job) {
                   return job.drive() != drive || job.has_file() ||
                          (job.given_up && now >= job.started + time_limit + stop_limit);
               });
    }

    void tell(Request &request) {
        if (!std::exchange(request.told, true)) {
            reply({.id = request.wire.id, .status = wire::Status::waiting});
        }
    }

    void give_up_held() {
        const auto now = Clock::now();
        std::erase_if(held_, [&](const Request &request) {
            if (now < deadline(request) && !dead(request.drive, now)) {
                return false;
            }
            fail(request.wire.id, "It takes too long to load");
            return true;
        });
        // Then nothing can start until one of the drives is back.
        if (jobs_.size() >= job_limit && std::ranges::all_of(jobs_, &Job::given_up)) {
            for (auto *requests : {&held_, &waiting_, &large_}) {
                for (const auto &request : std::exchange(*requests, {})) {
                    fail(request.wire.id, "Too many drives do not respond");
                }
            }
        }
    }

    void start_next() {
        for (std::size_t i = 0; i < held_.size();) {
            if (!may_start(held_[i].share) || waiting_for(held_[i].drive) >= drive_limit) {
                ++i;
                continue;
            }
            auto request = std::move(held_[i]);
            held_.erase(held_.begin() + static_cast<std::ptrdiff_t>(i));
            start(std::move(request));
        }
        while (!waiting_.empty() && may_start(Share::small)) {
            auto request = std::move(waiting_.front());
            waiting_.pop_front();
            begin(std::move(request));
        }
        while (!large_.empty() && may_start(Share::full)) {
            auto request = std::move(large_.front());
            large_.pop_front();
            start(std::move(request));
        }
    }

    // A new process has a turn from the start.
    bool may_start(Share share) const { return turn_left(share) && jobs_.size() < job_limit; }

    void wait() {
        std::vector<pollfd> watched{{.fd = shell, .events = POLLIN, .revents = 0},
                                    {.fd = wake_.get(), .events = POLLIN, .revents = 0}};
        auto next = Clock::time_point::max();
        const auto before = Clock::now();
        for (const auto &job : jobs_) {
            watched.push_back({.fd = job.pidfd.get(), .events = POLLIN, .revents = 0});
            const auto hopeless = job.started + time_limit + stop_limit;
            if (job.given_up && !held_.empty() && before < hopeless) {
                next = std::min(next, hopeless);
            }
            if (job.given_up || job.waits_for_turn()) {
                continue;
            }
            const bool may_lose_turn = job.has_turn && !job.progress->turn.used();
            next = std::min(next, job.started + (may_lose_turn ? prompt : time_limit));
        }
        for (const auto &request : held_) {
            next = std::min(next, deadline(request));
        }
        int timeout = -1;
        if (next != Clock::time_point::max()) {
            const auto left = std::chrono::ceil<std::chrono::milliseconds>(next - Clock::now());
            timeout = static_cast<int>(std::max(left, 0ms).count());
        }
        if (poll(watched.data(), watched.size(), timeout) < 0) {
            return;
        }
        std::uint64_t wanted = 0;
        static_cast<void>(read(wake_.get(), &wanted, sizeof(wanted)));
        std::size_t index = 1;
        const auto now = Clock::now();
        std::list<Job> ended;
        for (auto next_job = jobs_.begin(); next_job != jobs_.end();) {
            const auto job = next_job++;
            if (!job->noticed && job->has_file()) {
                job->noticed = true;
                saw_life(job->drive());
            }
            if (watched[++index].revents != 0) {
                ended.splice(ended.end(), jobs_, job);
                continue;
            }
            if (job->given_up || job->waits_for_turn()) {
                continue;
            }
            if (now >= job->started + time_limit) {
                // Not even this ends a process while its disk does not respond.
                kill(job->pid, SIGKILL);
                job->given_up = true;
                if (!std::exchange(staying_, true)) {
                    reply({.id = 0, .status = wire::Status::stay});
                }
                job->has_turn = false;
                if (job->progress->turn.used()) {
                    fail(job->request.wire.id, "It takes too long to draw", job->outcome->stamp);
                } else {
                    fail(job->request.wire.id, "It takes too long to load");
                }
            } else if (job->has_turn && now >= job->started + prompt &&
                       job->progress->turn.take_back()) {
                job->has_turn = false;
                tell(job->request);
            }
        }
        for (auto &job : ended) {
            finish(job);
        }
    }

    void begin(Request request) {
        const auto &wire = request.wire;
        if (request.by_name()) {
            if (!themes_) {
                themes_ = std::make_unique<IconThemes>(IconThemes::from_environment());
                slow_places_ = not_on_local_disks(themes_->places());
            }
            // Knowing the theme makes the next search faster. The folder of an
            // app can be anywhere, so that search has a process of its own.
            if (request.folder.empty() && slow_places_.empty()) {
                auto found =
                    themes_->find({.name = request.source,
                                   .theme = request.theme,
                                   .size = wire.width,
                                   .scale = wire.scale,
                                   .generic = (wire.flags & wire::Request::generic_names) != 0});
                if (!found) {
                    reply({.id = wire.id, .status = wire::Status::missing});
                    return;
                }
                request.found = std::move(*found);
            }
        }
        if (!answer_at_once(request)) {
            start(std::move(request));
        }
    }

    // Most icons were drawn before, and are still in memory although they are
    // files. Then nothing can wait, and no process of their own is needed.
    bool answer_at_once(const Request &request) const {
        const auto &wire = request.wire;
        if (request.attached() || wire.fit != Fit::icon ||
            (request.by_name() && request.found.empty())) {
            return false;
        }
        const auto &path = request.by_name() ? request.found : request.source;
        const auto known = look_up(path);
        if (known.state != Known::State::file) {
            return false;
        }
        const auto picture = load_drawn(cache_, request, version_of(path, known.stamp),
                                        color_for(request, path), false);
        const Fd pixels = picture ? memory_file() : Fd();
        if (!pixels || !write_all(pixels.get(), picture->pixels.as_bytes()) ||
            !seal(pixels.get())) {
            return false;
        }
        reply({.id = wire.id,
               .width = picture->pixels.width(),
               .height = picture->pixels.height(),
               .natural_width = picture->natural_width,
               .natural_height = picture->natural_height,
               .stamp = known.stamp,
               .status = wire::Status::ready,
               .flags = picture->flags},
              {}, pixels.get());
        return true;
    }

    void start(Request request) {
        const auto id = request.wire.id;
        Job job;
        job.request = std::move(request);
        job.pixels = memory_file();
        job.started = Clock::now();
        job.progress = share<Progress>();
        job.outcome = share<Outcome>();
        if (!job.pixels || !job.progress || !job.outcome) {
            fail(id, std::strerror(errno));
            return;
        }
        const pid_t parent = getpid();
        job.pid = fork();
        if (job.pid == 0) {
            // It must not outlive this one, not even while it waits for a disk.
            prctl(PR_SET_PDEATHSIG, SIGKILL);
            if (getppid() != parent) {
                _exit(0);
            }
            dup2(null_.get(), STDIN_FILENO);
            dup2(job.pixels.get(), STDOUT_FILENO);
            dup2(null_.get(), STDERR_FILENO);
            auto &outcome = *job.outcome;
            const auto enter = [&](std::uint32_t drive) {
                job.progress->drive = drive;
                return waiting_for(drive) < drive_limit;
            };
            const auto take_turn = [&] {
                job.progress->turn.use(wake_.get());
                // Nor does it need to reach into the other processes.
                job.progress.reset();
                jobs_.clear();
            };
            const auto end = make_picture(job.request, themes_.get(), slow_places_, cache_,
                                          svg_loaded_, enter, take_turn, outcome);
            if (!end) {
                const auto &message = end.error().message;
                std::memcpy(outcome.message.data(), message.data(),
                            std::min(message.size(), outcome.message.size()));
            }
            outcome.end = end.value_or(End::failed);
            _exit(0);
        }
        if (job.pid < 0) {
            fail(id, std::strerror(errno));
            return;
        }
        job.pidfd.reset(pidfd_open(job.pid, 0));
        jobs_.push_back(std::move(job));
    }

    // Checks everything again, because the file may have taken over the process.
    void finish(Job &job) {
        int status = 0;
        waitpid(job.pid, &status, 0);
        if (job.given_up) {
            return;
        }
        const auto &outcome = *job.outcome;
        const auto id = job.request.wire.id;
        const auto stamp = outcome.stamp;
        const End end =
            WIFEXITED(status) && WEXITSTATUS(status) == 0 ? outcome.end.load() : End::none;
        // Whatever went wrong, it may have been for lack of memory. Files that
        // are really broken fail quickly a second time.
        const bool decoded = job.progress->turn.used();
        if ((end == End::none || end == End::failed) && decoded &&
            job.request.share == Share::small) {
            job.request.share = Share::full;
            if (large_.size() < large_limit) {
                tell(job.request);
            }
            large_.push_back(std::move(job.request));
            return;
        }
        if (end != End::held) {
            saw_life(job.drive());
        }
        switch (end) {
        case End::ready:
        case End::cached:
            break;
        case End::missing:
            reply({.id = id, .status = wire::Status::missing});
            return;
        case End::needs_svg:
            if (auto ready = load_svg(); !ready) {
                fail(id, ready.error().message, stamp);
            } else if (job.request.again) {
                fail(id, "The decoder returned nonsense", stamp);
            } else {
                svg_loaded_ = true;
                job.request.again = true;
                waiting_.push_front(std::move(job.request));
            }
            return;
        case End::unchanged:
            reply({.id = id, .stamp = stamp, .status = wire::Status::unchanged});
            return;
        case End::held:
            if (decoded) {
                fail(id, "The decoder returned nonsense", stamp);
                return;
            }
            tell(job.request);
            job.request.drive = job.progress->drive;
            job.request.held_since = Clock::now();
            held_.push_back(std::move(job.request));
            return;
        case End::failed: {
            std::string message(outcome.message.data(),
                                strnlen(outcome.message.data(), outcome.message.size()));
            std::ranges::replace_if(
                message, [](char letter) { return letter < ' ' || letter > '~'; }, ' ');
            message.erase(message.find_last_not_of(' ') + 1);
            fail(id, message, stamp);
            return;
        }
        default: {
            const bool endless =
                WIFSIGNALED(status) && (WTERMSIG(status) == SIGXCPU || WTERMSIG(status) == SIGKILL);
            fail(id, endless ? "It takes too long to draw" : "The decoder crashed", stamp);
            return;
        }
        }
        const wire::Reply answer{
            .id = id,
            .width = outcome.width,
            .height = outcome.height,
            .natural_width = std::max(outcome.natural_width, 0),
            .natural_height = std::max(outcome.natural_height, 0),
            .stamp = stamp,
            .status = wire::Status::ready,
            .flags = outcome.flags,
        };
        struct stat info;
        if (!size_allowed(answer.width, answer.height) || !seal(job.pixels.get()) ||
            fstat(job.pixels.get(), &info) != 0 ||
            info.st_size != std::int64_t{answer.width} * answer.height * 4) {
            fail(id, "The decoder returned nonsense", stamp);
            return;
        }
        reply(answer, {}, job.pixels.get());
        const std::string_view version(outcome.version.data(),
                                       strnlen(outcome.version.data(), outcome.version.size()));
        if (end == End::cached || version.empty() || job.request.attached() ||
            static_cast<std::size_t>(info.st_size) > cached_bytes) {
            return;
        }
        auto pixels = Pixels::from_memory_file(job.pixels.get(), answer.width, answer.height);
        if (pixels) {
            auto key = cache_key(job.request, version);
            if (answer.flags == wire::Reply::follows_color &&
                (job.request.wire.flags & wire::Request::with_color) != 0) {
                key += color_key(job.request.wire.color);
            }
            cache_.store(key, {.pixels = std::move(*pixels),
                               .natural_width = answer.natural_width,
                               .natural_height = answer.natural_height,
                               .flags = answer.flags});
        }
    }

    DiskCache cache_{cache_folder()};
    Fd null_;
    // Counts the processes that have asked for a turn.
    Fd wake_;
    std::unique_ptr<IconThemes> themes_;
    // Their folders that are not on disks of this computer. If there are any, this
    // process does not search the themes itself.
    std::vector<std::string> slow_places_;
    bool svg_loaded_ = false;
    // Has asked the shell to let it run on.
    bool staying_ = false;
    std::deque<Request> waiting_;
    // For which the small share was not enough.
    std::deque<Request> large_;
    // Whose drive has enough to do.
    std::deque<Request> held_;
    struct Alive {
        std::uint32_t drive;
        Clock::time_point when;
    };
    // When a drive last had a file for someone.
    std::vector<Alive> alive_;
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
