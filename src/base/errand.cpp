#include "base/errand.hpp"

#include "base/pack.hpp"
#include "base/process.hpp"

#include <algorithm>
#include <array>
#include <cerrno>
#include <charconv>
#include <csignal>
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#include <linux/mount.h>
#include <linux/openat2.h>
#include <list>
#include <optional>
#include <poll.h>
#include <spawn.h>
#include <sys/epoll.h>
#include <sys/pidfd.h>
#include <sys/prctl.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <sys/wait.h>
#include <thread>
#include <unistd.h>
#include <utility>

namespace minnow {
namespace {

using Clock = Loop::Clock;

// More wait until one of them has ended. A drive that does not answer holds up
// nobody who asks another one.
constexpr std::ptrdiff_t most_per_drive = 8;

// What statfs(2) calls f_type. Those that are not here may need the network or
// another program: nfs, cifs, fuse, ceph, 9p and so on. overlay is not here,
// because it can lie on one of them.
constexpr std::array<std::uint64_t, 20> local_file_systems{
    0xef53,     // ext2 to ext4
    0x9123683e, // btrfs
    0x58465342, // xfs
    0xf2f52010, // f2fs
    0xca451a4e, // bcachefs
    0x2fc12fc1, // zfs
    0x3153464a, // jfs
    0x4d44,     // fat
    0x2011bab0, // exfat
    0x7366746e, // ntfs3
    0x9660,     // iso9660
    0x15013346, // udf
    0x73717368, // squashfs
    0xe0f5e1e2, // erofs
    0x01021994, // tmpfs
    0x858458f6, // ramfs
    0x9fa0,     // proc
    0x62656572, // sysfs
    0x63677270, // cgroup2
    0x64626720, // debugfs
};

// These have no disk either, and do not remember what is missing.
constexpr std::array<std::uint64_t, 5> memory_file_systems{0x01021994, 0x858458f6, 0x9fa0,
                                                           0x62656572, 0x63677270};

struct Place {
    bool local = false;
    bool in_memory = false;
    // Which file system it is, in words that nothing else has.
    std::string device{};
};

// Never waits.
Place place_of(const Fd &file) {
    Place place;
    struct statx info{};
    if (statx(file.get(), "", AT_EMPTY_PATH | AT_STATX_DONT_SYNC, STATX_MNT_ID_UNIQUE, &info) !=
        0) {
        return place;
    }
    place.device =
        "device " + std::to_string(info.stx_dev_major) + ':' + std::to_string(info.stx_dev_minor);
    // Unlike statfs(), this does not ask the file system. Before Linux 6.8 there
    // is nothing like it, and then every file counts as far away.
    if ((info.stx_mask & STATX_MNT_ID_UNIQUE) != 0) {
        mnt_id_req request{};
        request.size = MNT_ID_REQ_SIZE_VER0;
        request.mnt_id = info.stx_mnt_id;
        request.param = STATMOUNT_SB_BASIC;
        struct statmount mounted{};
        if (syscall(SYS_statmount, &request, &mounted, sizeof(mounted), 0) == 0 &&
            (mounted.mask & STATMOUNT_SB_BASIC) != 0) {
            place.local = std::ranges::contains(local_file_systems, mounted.sb_magic);
            place.in_memory = std::ranges::contains(memory_file_systems, mounted.sb_magic);
        }
    }
    return place;
}

Fd open_if_remembered(const char *path, unsigned flags) {
    open_how how{};
    how.flags = O_PATH | O_CLOEXEC | flags;
    how.resolve = RESOLVE_CACHED;
    return Fd(static_cast<int>(syscall(SYS_openat2, AT_FDCWD, path, &how, sizeof(how))));
}

// Opens a path, only to look at it, if the kernel remembers the way. Otherwise
// errno is EAGAIN. Never waits.
Fd open_remembered(const char *path, bool follow) {
    // The kernel also says EAGAIN if anybody mounts something during its walk, wherever
    // that is. A walk to the root shows whether that happens now. It has to take at least
    // as long as the walk along the path, or it often succeeds where that one fails. This
    // many successes in a row are no accident.
    constexpr int enough = 10;
    constexpr int most_attempts = 1000;
    // Three dots take as long as one name.
    constexpr std::size_t dots = 3;
    constexpr std::size_t most_names = 40;
    static constexpr auto detour = [] {
        std::array<char, most_names * dots * 2 + 2> text{};
        for (std::size_t i = 0; i + 1 < text.size(); ++i) {
            text[i] = i % 2 == 0 ? '/' : '.';
        }
        return text;
    }();
    const auto names = static_cast<std::size_t>(std::ranges::count(std::string_view(path), '/'));
    const char *const root = &detour[(most_names - std::min(names + 1, most_names)) * dots * 2];
    for (int attempt = 0, calm = 0; attempt < most_attempts && calm < enough; ++attempt) {
        Fd file = open_if_remembered(path, follow ? 0U : static_cast<unsigned>(O_NOFOLLOW));
        if (file || errno != EAGAIN) {
            return file;
        }
        calm = open_if_remembered(root, 0) ? calm + 1 : 0;
    }
    errno = EAGAIN;
    return {};
}

// Where the kernel remembers a path to lead, or an errno value. Never waits.
std::expected<Place, int> look_up(const char *path, bool follow) {
    const Fd file = open_remembered(path, follow);
    if (!file) {
        return std::unexpected(errno);
    }
    return place_of(file);
}

struct Obstacle {
    // The folder up to which the kernel knows the path.
    std::string folder;
    Place place;
    // The first part it does not know, and what comes after that.
    std::string rest;
};

Obstacle find_obstacle(const std::string &path) {
    for (auto end = path.size(); end > 0;) {
        const auto slash = path.rfind('/', end - 1);
        if (slash == std::string::npos) {
            break;
        }
        auto folder = slash == 0 ? "/" : path.substr(0, slash);
        if (auto place = look_up(folder.c_str(), true)) {
            return {std::move(folder), std::move(*place), path.substr(slash + 1)};
        }
        end = slash;
    }
    return {".", look_up(".", true).value_or(Place{}), path};
}

// In /proc and /sys, the kernel says that it does not know what it has to look
// at more closely. There this is safe, as long as the path does not leave.
Reach walk_in_memory(const Obstacle &found, bool follow) {
    Fd folder(open(found.folder.c_str(), O_PATH | O_CLOEXEC));
    std::string rest = found.rest;
    for (int links = 0; !rest.empty();) {
        const auto slash = std::min(rest.find('/'), rest.size());
        const auto name = rest.substr(0, slash);
        rest.erase(0, slash + 1);
        if (name.empty()) {
            continue;
        }
        Fd part(openat(folder.get(), name.c_str(), O_PATH | O_NOFOLLOW | O_CLOEXEC));
        if (!part) {
            return errno == ENOENT || errno == ENOTDIR ? Reach::nothing : Reach::away;
        }
        struct stat info{};
        if (!place_of(part).in_memory || fstat(part.get(), &info) != 0) {
            return Reach::away;
        }
        if (!S_ISLNK(info.st_mode) || (rest.empty() && !follow)) {
            folder = std::move(part);
            continue;
        }
        std::array<char, 256> target;
        const auto size = readlinkat(part.get(), "", target.data(), target.size());
        if (size <= 0 || static_cast<std::size_t>(size) == target.size() || target[0] == '/' ||
            ++links > 8) {
            return Reach::away;
        }
        rest.insert(0, std::string(target.data(), static_cast<std::size_t>(size)) + '/');
    }
    return Reach::ready;
}

// Where a link leads if the kernel remembers it, or nothing. Only for links on
// disks of this computer.
std::string remembered_link(const std::string &path) {
    const Fd link = open_remembered(path.c_str(), false);
    std::array<char, 4096> target;
    const auto size = link ? readlinkat(link.get(), "", target.data(), target.size()) : -1;
    return size <= 0 || static_cast<std::size_t>(size) == target.size()
               ? std::string()
               : std::string(target.data(), static_cast<std::size_t>(size));
}

// The path up to which the kernel knows it, with links followed as far as possible.
struct Known {
    // Set if it knows all of it.
    std::optional<Place> place;
    Fd file;
    Obstacle obstacle;
    std::string path;
};

Known follow(std::string path) {
    constexpr int most_links = 40;
    for (int links = 0;; ++links) {
        if (Fd file = open_remembered(path.c_str(), true)) {
            if (auto place = place_of(file); !place.device.empty()) {
                return {.place = std::move(place),
                        .file = std::move(file),
                        .obstacle = {},
                        .path = std::move(path)};
            }
        }
        auto found = find_obstacle(path);
        const auto end = std::min(found.rest.find('/'), found.rest.size());
        const auto folder = found.folder + '/';
        const auto target = found.place.local && links < most_links
                                ? remembered_link(folder + found.rest.substr(0, end))
                                : std::string();
        if (target.empty()) {
            return {.place = {}, .file = {}, .obstacle = std::move(found), .path = std::move(path)};
        }
        path = (target.starts_with('/') ? "" : folder) + target + found.rest.substr(end);
    }
}

// Whether there is certainly nothing where the kernel does not know how a path goes on.
bool is_missing(const Fd &folder, const Obstacle &found) {
    const auto name = found.rest.substr(0, found.rest.find('/'));
    if (found.place.in_memory) {
        // A drive can be mounted there after all, and must not be asked.
        open_how how{};
        how.flags = O_PATH | O_CLOEXEC | O_NOFOLLOW;
        how.resolve = RESOLVE_NO_XDEV;
        const Fd file(
            static_cast<int>(syscall(SYS_openat2, folder.get(), name.c_str(), &how, sizeof(how))));
        return !file && errno == ENOENT;
    }
    return !open_remembered((found.folder + '/' + name).c_str(), false) && errno == ENOENT;
}

struct Hurdle {
    // Paths with the same name here wait for the same drive.
    std::string name;
    // The drive that has the first unknown part of the path.
    std::string drive;
    // It seems to be on a disk of this computer. Only a link that the kernel does
    // not know yet could lead away.
    bool near = false;
};

// What keeps a path from being ready.
Hurdle hurdle(const std::string &path) {
    const auto known = follow(path);
    if (known.place) {
        return {
            .name = known.place->device, .drive = known.place->device, .near = known.place->local};
    }
    const auto &[folder, place, rest] = known.obstacle;
    return {.name = place.local || place.device.empty()
                        ? folder + '/' + rest.substr(0, rest.find('/'))
                        : place.device,
            .drive = place.device,
            .near = place.local};
}

// Every process that has not ended yet, also those that nobody waits for any more.
struct Child {
    pid_t pid;
    std::string path;
    Hurdle hurdle;
    // Somebody waited for it in vain.
    bool overdue = false;
    // An errand looks after it.
    bool owned = true;
    // It was started by an errand, which has told us about it.
    bool adopted = false;
    // It has left the service that Minnow runs in, or never has to.
    bool apart = false;
    // For one that is adopted, and for one that nobody looks after while others wait
    // for it to end.
    Fd handle{};
    Loop::Watch end{};
};

// A list never moves them. Moving one over another would close the handle before the
// watch ends, and epoll would go on with it as long as another errand has a copy.
std::list<Child> children;

// Whether this is the process of an errand.
bool in_errand = false;
// Leads to whoever has started this errand.
int way_back = -1;
// Drives that have answered this errand.
std::vector<std::string> answered;

void forget_ended() {
    std::erase_if(children, [](const Child &child) {
        if (child.owned) {
            return false;
        }
        if (child.adopted && !in_errand) {
            pollfd item{.fd = child.handle.get(), .events = POLLIN, .revents = 0};
            return poll(&item, 1, 0) > 0;
        }
        const auto ended = waitpid(child.pid, nullptr, WNOHANG);
        // An errand also knows about those of the shell.
        return ended > 0 || (ended < 0 && kill(child.pid, 0) != 0);
    });
}

// Whether somebody else has waited in vain for what this one waits for.
bool known_to_hang(const Hurdle &hurdle, pid_t except = -1) {
    forget_ended();
    return std::ranges::any_of(children, [&](const Child &child) {
        return child.overdue && child.pid != except && child.hurdle.name == hurdle.name;
    });
}

bool has_room(const Hurdle &hurdle) {
    const auto full = [&] {
        return std::ranges::count(children, hurdle.drive, [](const Child &child) {
                   return child.hurdle.drive;
               }) >= most_per_drive;
    };
    forget_ended();
    if (full()) {
        // Some may have followed a link to another drive in the meantime.
        for (auto &child : children) {
            if (child.hurdle.near) {
                child.hurdle = minnow::hurdle(child.path);
            }
        }
    }
    return !full();
}

bool write_all(int fd, std::string_view data) {
    while (!data.empty()) {
        const auto size = write(fd, data.data(), data.size());
        if (size > 0) {
            data.remove_prefix(static_cast<std::size_t>(size));
        } else if (errno != EINTR) {
            return false;
        }
    }
    return true;
}

// Set in the size of a message that is about a process: its number and what it asks for.
constexpr std::uint32_t about_process = std::uint32_t{1} << 31;

// An errand may end before the processes that it has started, because these cannot
// always be stopped. So each of them tells the shell about itself before it touches a
// drive, or the shell would start more and more.
bool introduce(pid_t pid, const std::string &path) {
    const auto text = Packer().add(pid).add(path).take();
    // In one piece, because the errand writes there too.
    return write_all(way_back,
                     Packer().add(static_cast<std::uint32_t>(text.size()) | about_process).take() +
                         text);
}

void adopt(std::string_view text, bool overdue) {
    Unpacker from(text);
    const auto pid = from.number<pid_t>();
    auto path = from.text();
    if (in_errand) {
        introduce(pid, path);
    }
    Fd handle(pidfd_open(pid, 0));
    if (!handle || std::ranges::contains(children, pid, &Child::pid)) {
        return;
    }
    auto obstacle = hurdle(path);
    children.push_back({.pid = pid,
                        .path = std::move(path),
                        .hurdle = std::move(obstacle),
                        .overdue = overdue,
                        .owned = false,
                        .adopted = true,
                        .handle = std::move(handle)});
}

[[noreturn]] void run_child(int pipe, const Errand::Options &options, pid_t parent) noexcept {
    std::signal(SIGPIPE, SIG_IGN);
    if (std::exchange(in_errand, true) && !introduce(getpid(), options.path)) {
        _exit(0);
    }
    way_back = pipe;
    std::signal(SIGALRM, SIG_DFL);
    for (const int signal : {SIGTERM, SIGINT, SIGHUP}) {
        std::signal(signal, options.must_finish ? SIG_IGN : SIG_DFL);
    }
    if (options.must_finish) {
        // It may outlive Minnow, and somebody may wait for the end of its output.
        const Fd nowhere(open("/dev/null", O_RDWR | O_CLOEXEC));
        for (const int stream : {STDIN_FILENO, STDOUT_FILENO, STDERR_FILENO}) {
            dup2(nowhere.get(), stream);
        }
    } else {
        prctl(PR_SET_PDEATHSIG, SIGKILL);
        if (getppid() != parent) {
            _exit(0);
        }
    }
    // Everything else must close when Minnow closes it, such as the connection
    // to the compositor.
    const auto [low, high] = std::minmax(pipe, options.keep);
    if (low > STDERR_FILENO + 1) {
        close_range(STDERR_FILENO + 1, static_cast<unsigned>(low) - 1, 0);
    } else if (low < 0 && high > STDERR_FILENO + 1) {
        close_range(STDERR_FILENO + 1, static_cast<unsigned>(high) - 1, 0);
    }
    if (low >= 0 && high > low + 1) {
        close_range(static_cast<unsigned>(low) + 1, static_cast<unsigned>(high) - 1, 0);
    }
    close_range(static_cast<unsigned>(high) + 1, ~0U, 0);
    // The shell looks after these. Their descriptors are closed here, and must not be
    // closed again when something else has their numbers.
    for (auto &child : children) {
        child.owned = false;
        child.end = {};
        child.handle.reset();
    }
    try {
        options.work([&](std::string_view message) {
            const auto size = static_cast<std::uint32_t>(message.size());
            std::array<char, sizeof(size)> start;
            std::memcpy(start.data(), &size, sizeof(size));
            if ((!write_all(pipe, {start.data(), start.size()}) || !write_all(pipe, message)) &&
                !options.must_finish) {
                _exit(0);
            }
        });
    } catch (...) {
        _exit(1);
    }
    _exit(0);
}

struct Started {
    pid_t pid;
    Fd pipe;
};

std::optional<Started> start_child(const Errand::Options &options, Hurdle hurdle) {
    std::array<int, 2> ends;
    if (pipe2(ends.data(), O_CLOEXEC) != 0) {
        return std::nullopt;
    }
    Fd ours(ends[0]);
    const Fd theirs(ends[1]);
    fcntl(ours.get(), F_SETFL, O_NONBLOCK);
    const pid_t parent = getpid();
    const pid_t pid = fork();
    if (pid == 0) {
        run_child(theirs.get(), options, parent);
    }
    if (pid < 0) {
        return std::nullopt;
    }
    children.push_back({.pid = pid, .path = options.path, .hurdle = std::move(hurdle)});
    return Started{pid, std::move(ours)};
}

Child &child_of(pid_t pid) {
    return *std::ranges::find(children, pid, &Child::pid);
}

// Nobody reads its pipe any more.
void let_go(pid_t pid) {
    child_of(pid).owned = false;
    forget_ended();
}

// Its pipe is closed, so it ends in this moment, unless closing its files hangs.
void reap(pid_t pid) {
    if (const Fd ended(pidfd_open(pid, 0)); ended) {
        pollfd item{.fd = ended.get(), .events = POLLIN, .revents = 0};
        poll(&item, 1, 10);
    }
    let_go(pid);
}

// Takes what is there. Returns false after the end.
bool read_some(int fd, std::string &into) {
    std::array<char, 16384> buffer;
    while (true) {
        const auto size = read(fd, buffer.data(), buffer.size());
        if (size > 0) {
            into.append(buffer.data(), static_cast<std::size_t>(size));
        } else if (size == 0 || (errno != EINTR && errno != EAGAIN)) {
            return false;
        } else if (errno == EAGAIN) {
            return true;
        }
    }
}

// overdue: whether somebody has waited in vain for the processes of the errand that
// have not ended yet.
std::vector<std::string> take_messages(std::string &data, bool overdue) {
    std::vector<std::string> messages;
    std::size_t at = 0;
    std::uint32_t size = 0;
    while (data.size() - at >= sizeof(size)) {
        std::memcpy(&size, data.data() + at, sizeof(size));
        const bool about = (size & about_process) != 0;
        size &= ~about_process;
        if (data.size() - at - sizeof(size) < size) {
            break;
        }
        if (about) {
            adopt(std::string_view(data).substr(at + sizeof(size), size), overdue);
        } else {
            messages.emplace_back(data, at + sizeof(size), size);
        }
        at += sizeof(size) + size;
    }
    data.erase(0, at);
    return messages;
}

// Returns whether there is something to read, or false when the time is over.
bool wait_for(int fd, Clock::time_point until) {
    while (true) {
        const auto left = std::chrono::ceil<std::chrono::milliseconds>(until - Clock::now());
        pollfd item{.fd = fd, .events = POLLIN, .revents = 0};
        const int ready = poll(&item, 1, static_cast<int>(std::max<std::int64_t>(left.count(), 0)));
        if (ready > 0) {
            return true;
        }
        if (ready == 0 || errno != EINTR) {
            return false;
        }
    }
}

// Waits until a process says something. It gets more time for a disk of this
// computer. Returns false when the time is over, or if the drive is known not to
// answer.
bool wait_for_answer(pid_t pid, int fd, Clock::time_point until, Clock::time_point until_near) {
    for (auto pause = std::chrono::milliseconds(5);; pause *= 2) {
        const auto [name, drive, near] = child_of(pid).hurdle;
        const auto end = near ? until_near : until;
        // A link on this computer can lead to a network drive. The kernel knows
        // where as soon as the process has read it.
        const auto next = near ? std::min(end, Clock::now() + pause) : end;
        if (wait_for(fd, next)) {
            return true;
        }
        auto &child = child_of(pid);
        if (near) {
            child.hurdle = hurdle(child.path);
        }
        if (next == end || (child.hurdle.name != name && known_to_hang(child.hurdle, pid))) {
            child_of(pid).overdue = true;
            return false;
        }
    }
}

std::string read_proc(const std::string &path) {
    const Fd file(open(path.c_str(), O_RDONLY | O_CLOEXEC));
    std::string text;
    std::array<char, 4096> part;
    for (ssize_t size = 0; file && (size = read(file.get(), part.data(), part.size())) > 0;) {
        text.append(part.data(), static_cast<std::size_t>(size));
    }
    return text;
}

// Whether somebody has already killed this process, but it is still there.
bool cannot_end(const std::string &pid) {
    const auto status = read_proc("/proc/" + pid + "/status");
    return std::ranges::any_of(std::array{"\nSigPnd:\t", "\nShdPnd:\t"},
                               [&](std::string_view name) {
                                   std::uint64_t signals = 0;
                                   const auto at = status.find(name);
                                   if (at != std::string::npos) {
                                       std::from_chars(status.data() + at + name.size(),
                                                       status.data() + status.size(), signals, 16);
                                   }
                                   return (signals >> (SIGKILL - 1) & 1) != 0;
                               });
}

// Processes in the same group of the kernel as this one, which is the service, that
// have been killed but wait for a drive. Not only errands do that: also processes that
// load pictures or fonts, and programs that the config has started.
std::vector<pid_t> find_stuck() {
    const auto own = read_proc("/proc/self/cgroup");
    const auto start = own.find("0::/");
    if (start == std::string::npos) {
        return {};
    }
    const auto group = own.substr(start + 3, own.find('\n', start) - start - 3);
    const auto list = "/sys/fs/cgroup" + group + "/cgroup.procs";
    // Most of them are only about to end.
    constexpr auto pause = std::chrono::milliseconds(10);
    std::vector<pid_t> stuck;
    for (int attempt = 0; attempt < 10; ++attempt) {
        stuck.clear();
        const auto members = read_proc(list);
        for (std::string_view rest = members; !rest.empty();) {
            const std::string pid(rest.substr(0, rest.find('\n')));
            rest.remove_prefix(std::min(pid.size() + 1, rest.size()));
            if (cannot_end(pid)) {
                stuck.push_back(std::atoi(pid.c_str()));
            }
        }
        if (stuck.empty()) {
            break;
        }
        std::this_thread::sleep_for(pause);
    }
    return stuck;
}

// Asks systemd for a scope, which is a group of processes of its own. A program
// does that, because it has to work without the loop, also at the very end. Returns
// its process, or -1.
pid_t give_scope(const std::string &busctl, pid_t pid) {
    const auto number = std::to_string(pid);
    // The words that follow describe the name, the mode, three properties and no other
    // units. At the end of the session, the process gets 15 seconds.
    auto line = "busctl --user --quiet call org.freedesktop.systemd1 /org/freedesktop/systemd1 "
                "org.freedesktop.systemd1.Manager StartTransientUnit ssa(sv)a(sa(sv)) "
                "minnow-drive-" +
                number + ".scope fail 3 PIDs au 1 " + number +
                " TimeoutStopUSec t 15000000 CollectMode s inactive-or-failed 0";
    std::vector<char *> arguments{line.data()};
    for (char &c : line) {
        if (c == ' ') {
            c = '\0';
            arguments.push_back(&c + 1);
        }
    }
    arguments.push_back(nullptr);
    posix_spawn_file_actions_t actions;
    posix_spawn_file_actions_init(&actions);
    for (const int stream : {STDIN_FILENO, STDOUT_FILENO, STDERR_FILENO}) {
        posix_spawn_file_actions_addopen(&actions, stream, "/dev/null", O_RDWR, 0);
    }
    pid_t helper = -1;
    if (posix_spawn(&helper, busctl.c_str(), &actions, nullptr, arguments.data(), environ) != 0) {
        helper = -1;
    }
    posix_spawn_file_actions_destroy(&actions);
    return helper;
}

} // namespace

Reach reach(const std::string &path, bool follow) {
    const auto place = look_up(path.c_str(), follow);
    if (place) {
        return place->local ? Reach::ready : Reach::away;
    }
    switch (place.error()) {
    case ENOENT:
    case ENOTDIR:
        return Reach::nothing;
    // The kernel would refuse anybody who tries.
    case EACCES:
    case ELOOP:
    case ENAMETOOLONG:
        return Reach::ready;
    default:
        break;
    }
    const auto found = find_obstacle(path);
    return found.place.in_memory ? walk_in_memory(found, follow) : Reach::away;
}

bool reachable(const std::string &path) {
    return in_errand || reach(path) != Reach::away;
}

Destination destination(const std::string &path) {
    auto known = follow(path);
    const auto &start = known.place ? known.path : known.obstacle.folder;
    const auto &place = known.place ? *known.place : known.obstacle.place;
    Destination found{.path = {}, .drive = place.local ? "" : place.device, .certain = true};
    // Asking twice for the same path can give two answers: the kernel does not follow a
    // new link without waiting once it has to note when the link was read.
    if (!known.place) {
        known.file = open_remembered(start.c_str(), true);
        found.certain = known.file && place.local && is_missing(known.file, known.obstacle);
    }
    auto &result = found.path;
    if (known.file) {
        std::array<char, 4096> name;
        const auto size = readlink(("/proc/self/fd/" + std::to_string(known.file.get())).c_str(),
                                   name.data(), name.size());
        result.assign(name.data(), static_cast<std::size_t>(std::max<ssize_t>(size, 0)));
    }
    if (result.empty()) {
        result = start;
        found.certain = false;
    }
    std::string_view rest = known.place ? std::string_view() : known.obstacle.rest;
    while (!rest.empty()) {
        const auto name = rest.substr(0, rest.find('/'));
        rest.remove_prefix(std::min(name.size() + 1, rest.size()));
        if (!name.empty() && name != ".") {
            result += result.ends_with('/') ? "" : "/";
            result += name;
        }
    }
    return found;
}

struct Errand::State : std::enable_shared_from_this<State> {
    State(Loop &loop, Options &&options)
        : loop(loop), options(std::move(options)), end_soon(loop, [this] { deliver(); }) {}

    void begin() {
        auto started = start_child(options, obstacle);
        if (started) {
            pid = started->pid;
            pipe = std::move(started->pipe);
            if (auto result = loop.watch(pipe.get(), EPOLLIN, [this](auto) { ready(); })) {
                watch = std::move(*result);
                return;
            }
            stop(true);
        }
        if (options.must_finish) {
            // Waiting for the disk is better than losing something.
            options.work([this](std::string_view message) {
                const auto size = static_cast<std::uint32_t>(message.size());
                data.append(reinterpret_cast<const char *>(&size), sizeof(size));
                data += message;
            });
        }
        end_soon.start({});
    }

    void ready() {
        if (read_some(pipe.get(), data)) {
            return;
        }
        watch = {};
        pipe.reset();
        reap(std::exchange(pid, -1));
        deliver();
    }

    void deliver() {
        const auto self = shared_from_this();
        ended = true;
        auto messages = take_messages(data, true);
        if (const auto answer = options.answer) {
            answer(std::move(messages));
        }
        begin_waiting();
    }

    void stop(bool by_force) noexcept {
        watch = {};
        end_soon.stop();
        std::erase(waiting, this);
        if (pid > 0) {
            if (by_force) {
                kill(pid, SIGKILL);
            }
            read_some(pipe.get(), data);
            take_messages(data, false);
            pipe.reset();
            let_go(std::exchange(pid, -1));
        }
    }

    static void begin_waiting() {
        for (std::size_t i = 0; i < waiting.size();) {
            auto *next = waiting[i];
            if (next->obstacle.near) {
                next->obstacle = hurdle(next->options.path);
            }
            if (has_room(next->obstacle)) {
                waiting.erase(waiting.begin() + static_cast<std::ptrdiff_t>(i));
                next->begin();
            } else {
                ++i;
            }
        }
        // Nobody else would notice when one that was given up ends at last.
        for (auto &child : children) {
            if (waiting.empty()) {
                child.end = {};
                if (!child.adopted) {
                    child.handle.reset();
                }
            } else if (!child.owned && !child.end) {
                if (!child.adopted) {
                    child.handle.reset(pidfd_open(child.pid, 0));
                }
                if (auto end = waiting.front()->loop.watch(child.handle.get(), EPOLLIN,
                                                           [](auto) { begin_waiting(); })) {
                    child.end = std::move(*end);
                }
            }
        }
    }

    Loop &loop;
    Options options;
    Loop::Timer end_soon;
    Hurdle obstacle;
    std::string data;
    Fd pipe;
    Loop::Watch watch;
    pid_t pid = -1;
    bool ended = false;

    static std::vector<State *> waiting;
};

std::vector<Errand::State *> Errand::State::waiting;

Errand::Errand(Loop &loop, Options options)
    : state_(std::make_shared<State>(loop, std::move(options))) {
    state_->obstacle = hurdle(state_->options.path);
    if (!state_->options.must_finish && !has_room(state_->obstacle)) {
        State::waiting.push_back(state_.get());
        State::begin_waiting();
    } else {
        state_->begin();
    }
}

Errand &Errand::operator=(Errand &&other) noexcept {
    if (this != &other) {
        const Errand old(std::move(*this));
        state_ = std::move(other.state_);
    }
    return *this;
}

Errand::~Errand() {
    if (state_ && !state_->ended) {
        state_->stop(!state_->options.must_finish);
        state_->options.answer = nullptr;
        state_->ended = true;
        State::begin_waiting();
    }
}

bool Errand::running() const noexcept {
    return state_ && !state_->ended;
}

Fd Errand::process() const noexcept {
    return Fd(running() && state_->pid > 0 ? pidfd_open(state_->pid, 0) : -1);
}

void Errand::wait(Clock::time_point until, Clock::time_point until_near) {
    // The answer may destroy this.
    const auto state = state_;
    if (!state || state->ended) {
        return;
    }
    if (state->end_soon.running()) {
        state->end_soon.stop();
        state->deliver();
        return;
    }
    if (state->pid > 0 && !state->options.must_finish &&
        known_to_hang(child_of(state->pid).hurdle, state->pid)) {
        return;
    }
    while (!state->ended && state->pid > 0) {
        if (!wait_for_answer(state->pid, state->pipe.get(), until, until_near)) {
            return;
        }
        state->ready();
    }
}

Result<std::string> Errand::ask(const std::string &path, const std::function<std::string()> &work) {
    auto what = hurdle(path);
    if (in_errand) {
        // The next unknown part is on this computer, so looking at it is safe. That
        // shows whether it leads away.
        struct stat info{};
        for (std::string last; what.near && what.name != last; what = hurdle(path)) {
            last = what.name;
            static_cast<void>(lstat(last.c_str(), &info));
        }
        if (what.near || std::ranges::contains(answered, what.name)) {
            return work();
        }
    }
    const auto no_answer = [&](bool near) {
        return near ? failure("The disk with " + path +
                                  " takes too long to answer. Try again in a moment",
                              EAGAIN)
                    : failure("The drive with " + path + " does not answer", ETIMEDOUT);
    };
    // Whoever began this errand may give up at any time, but its processes stay. In the
    // shell, one that got no answer is enough to know about a drive.
    for (const auto end = Clock::now() + errand_patience;
         in_errand && !known_to_hang(what) && !has_room(what);) {
        if (Clock::now() >= end) {
            return no_answer(what.near);
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    if (known_to_hang(what)) {
        return no_answer(what.near);
    }
    auto child = start_child({.path = path, .work = [&](const Send &send) { send(work()); }},
                             std::move(what));
    if (!child) {
        return system_failure("Could not ask for " + path, errno);
    }
    const auto now = Clock::now();
    const auto until = now + (in_errand ? errand_patience : drive_patience);
    const auto until_near = now + std::max(drive_patience, disk_patience);
    std::string data;
    while (true) {
        if (!wait_for_answer(child->pid, child->pipe.get(), until, until_near)) {
            // It stays, so that everybody knows about this drive until it answers.
            const bool near = child_of(child->pid).hurdle.near;
            take_messages(data, false);
            let_go(child->pid);
            return no_answer(near);
        }
        if (!read_some(child->pipe.get(), data)) {
            break;
        }
    }
    if (in_errand) {
        answered.push_back(child_of(child->pid).hurdle.name);
    }
    child->pipe.reset();
    reap(child->pid);
    auto messages = take_messages(data, true);
    if (messages.empty()) {
        return failure("Could not ask for " + path + ": it was stopped", EIO);
    }
    return std::move(messages.front());
}

void Errand::leave_service(Loop::Duration patience) {
    const char *const service = std::getenv("SYSTEMD_EXEC_PID");
    forget_ended();
    if (!service || service != std::to_string(getpid())) {
        return;
    }
    if (patience > Loop::Duration::zero()) {
        for (const pid_t pid : find_stuck()) {
            if (!std::ranges::contains(children, pid, &Child::pid)) {
                children.push_back({.pid = pid, .path = {}, .hurdle = {}, .owned = false});
            }
        }
    }
    if (std::ranges::all_of(children, &Child::apart)) {
        return;
    }
    const auto busctl = find_program("busctl");
    if (!busctl) {
        return;
    }
    std::vector<pid_t> helpers;
    for (auto &child : children) {
        if (!std::exchange(child.apart, true)) {
            helpers.push_back(give_scope(*busctl, child.pid));
        }
    }
    std::erase(helpers, -1);
    for (const pid_t helper : helpers) {
        children.push_back(
            {.pid = helper, .path = {}, .hurdle = {}, .owned = false, .apart = true});
    }
    const auto until = Clock::now() + patience;
    for (const pid_t helper : helpers) {
        if (const Fd ended(pidfd_open(helper, 0)); ended && patience > Loop::Duration::zero()) {
            wait_for(ended.get(), until);
        }
    }
}

bool Errand::inside() noexcept {
    return in_errand;
}

Result<std::string> Errand::find_out(const std::string &path, const std::function<Found()> &work) {
    std::string away = path;
    if (reachable(path)) {
        auto found = work();
        if (found) {
            return std::move(*found);
        }
        away = std::move(found.error().path);
    }
    return ask(away, [&] { return work().value_or(""); });
}

Inquiry::Inquiry(Loop &loop, std::string path, Work work, Answer answer)
    : loop_(loop), path_(std::move(path)), work_(std::move(work)), answer_(std::move(answer)) {}

bool Inquiry::look(bool needed) {
    std::string away = path_;
    if (reachable(path_)) {
        auto found = work_();
        if (found) {
            stop();
            const auto answer = answer_;
            answer(std::move(*found));
            return true;
        }
        away = std::move(found.error().path);
    }
    if (errand_.running()) {
        again_ = true;
        return false;
    }
    ask(std::move(away));
    if (needed) {
        wait();
    } else {
        // The answer may destroy this, but not the errand.
        errand_.wait();
    }
    return false;
}

void Inquiry::wait() {
    const auto now = Clock::now();
    errand_.wait(now + drive_patience, now + std::max(drive_patience, disk_patience));
}

void Inquiry::stop() noexcept {
    errand_ = {};
    again_ = false;
}

void Inquiry::ask(std::string path) {
    errand_ =
        Errand(loop_, {.path = std::move(path),
                       .work = [this](const Errand::Send &send) { send(work_().value_or("")); },
                       .answer =
                           [this](std::vector<std::string> messages) {
                               const auto answer = answer_;
                               if (std::exchange(again_, false)) {
                                   ask(path_);
                               }
                               if (!messages.empty()) {
                                   answer(std::move(messages.front()));
                               }
                           }});
}

} // namespace minnow
