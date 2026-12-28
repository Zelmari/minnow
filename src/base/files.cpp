#include "base/files.hpp"

#include "base/pack.hpp"

#include <algorithm>
#include <array>
#include <cerrno>
#include <charconv>
#include <csignal>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <dirent.h>
#include <fcntl.h>
#include <memory>
#include <optional>
#include <poll.h>
#include <sys/epoll.h>
#include <sys/file.h>
#include <sys/inotify.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <system_error>
#include <thread>
#include <unistd.h>

namespace minnow {
namespace {

constexpr int max_links = 40;

bool is_dots(std::string_view name) {
    return name.empty() || name == ".";
}

std::string_view folder_of(std::string_view path) {
    const auto slash = path.rfind('/');
    return slash == std::string_view::npos ? "." : slash == 0 ? "/" : path.substr(0, slash);
}

std::optional<std::string> link_target(const std::string &path) {
    std::array<char, 4096> target;
    const auto size = readlink(path.c_str(), target.data(), target.size());
    if (size <= 0 || static_cast<std::size_t>(size) == target.size()) {
        return std::nullopt;
    }
    return std::string(target.data(), static_cast<std::size_t>(size));
}

int make_folders(const std::string &folder) {
    if (mkdir(folder.c_str(), 0700) == 0 || errno == EEXIST) {
        return 0;
    }
    if (errno != ENOENT) {
        return errno;
    }
    const std::string parent(folder_of(folder));
    if (parent == folder || parent == ".") {
        return ENOENT;
    }
    if (const int error = make_folders(parent); error != 0) {
        return error;
    }
    return mkdir(folder.c_str(), 0700) == 0 || errno == EEXIST ? 0 : errno;
}

// Of a file that is being written. The process and a number follow.
constexpr std::string_view unfinished = ".minnow-";

// Removes what programs left that were killed while they wrote a file here.
// Processes on another computer or in a container have numbers that say
// nothing here, so files that somebody may still be writing to stay.
void remove_unfinished(const std::string &folder) noexcept {
    constexpr std::time_t old_enough = 60;
    const std::unique_ptr<DIR, decltype([](DIR *dir) { closedir(dir); })> entries(
        opendir(folder.c_str()));
    while (const auto *entry = entries ? readdir(entries.get()) : nullptr) {
        std::string_view name(entry->d_name);
        if (!name.starts_with(unfinished)) {
            continue;
        }
        name.remove_prefix(unfinished.size());
        pid_t pid = 0;
        unsigned number = 0;
        const char *const end = name.data() + name.size();
        const auto first = std::from_chars(name.data(), end, pid);
        if (first.ec != std::errc{} || pid <= 0 || first.ptr == end || *first.ptr != '-') {
            continue;
        }
        const auto second = std::from_chars(first.ptr + 1, end, number);
        struct stat info{};
        if (second.ec == std::errc{} && second.ptr == end && kill(pid, 0) != 0 && errno == ESRCH &&
            fstatat(dirfd(entries.get()), entry->d_name, &info, AT_SYMLINK_NOFOLLOW) == 0 &&
            S_ISREG(info.st_mode) && std::time(nullptr) - info.st_mtime >= old_enough) {
            unlinkat(dirfd(entries.get()), entry->d_name, 0);
        }
    }
}

} // namespace

Result<std::string> full_path(std::string_view path) {
    if (path.starts_with('/')) {
        return std::string(path);
    }
    const char *home = std::getenv("HOME");
    if (home && (path == "~" || path.starts_with("~/"))) {
        return home + std::string(path.substr(1));
    }
    return failure("A path has to begin with / or ~/, not '" + std::string(path) + "'", EINVAL);
}

Result<std::string> read_file(const std::string &path, std::size_t limit) {
    const Fd file(open(path.c_str(), O_RDONLY | O_CLOEXEC | O_NONBLOCK | O_NOCTTY));
    struct stat info{};
    if (!file || fstat(file.get(), &info) != 0) {
        return system_failure("Could not read " + path, errno);
    }
    if (!S_ISREG(info.st_mode)) {
        return failure("Could not read " + path + ": it is not a file", EINVAL);
    }
    // Files in /proc say they are empty, and files in /sys say 4096 bytes.
    std::string text;
    auto room = std::min(std::max<std::size_t>(static_cast<std::size_t>(info.st_size), 1023) + 1,
                         limit + 1);
    std::size_t used = 0;
    for (;;) {
        ssize_t size = 0;
        text.resize_and_overwrite(room, [&](char *data, std::size_t) {
            size = read(file.get(), data + used, room - used);
            return used + static_cast<std::size_t>(std::max<ssize_t>(size, 0));
        });
        if (size < 0 && errno != EINTR) {
            return system_failure("Could not read " + path, errno);
        }
        if (size == 0) {
            break;
        }
        used = text.size();
        if (used > limit) {
            constexpr std::size_t mebibyte = std::size_t{1} << 20;
            return failure("Could not read " + path + ": it is larger than " +
                               (limit % mebibyte == 0 ? std::to_string(limit / mebibyte) + " MiB"
                                                      : std::to_string(limit) + " bytes"),
                           EFBIG);
        }
        if (used == room) {
            room = std::min(room * 2, limit + 1);
        }
    }
    text.shrink_to_fit();
    return text;
}

Result<std::string> read_file_in_time(const std::string &path, std::size_t limit) {
    return Errand::find_out(path, [&] { return pack(read_file(path, limit)); })
        .and_then([](const std::string &found) { return unpack_result(found); });
}

Result<void> write_file(const std::string &path, std::string_view text) {
    const auto failed = [&](int code) { return system_failure("Could not write " + path, code); };
    // Replacing a link would leave the file it leads to unchanged.
    std::string target = path;
    for (int links = 0;; ++links) {
        const auto next = link_target(target);
        if (!next) {
            break;
        }
        if (links == max_links) {
            return failed(ELOOP);
        }
        target = next->starts_with('/') ? *next : std::string(folder_of(target)) + '/' + *next;
    }
    struct stat info{};
    const bool exists = stat(target.c_str(), &info) == 0;
    if (exists && !S_ISREG(info.st_mode)) {
        return failure("Could not write " + path + ": it is not a file", EINVAL);
    }
    if (exists && access(target.c_str(), W_OK) != 0) {
        return failed(errno);
    }

    const std::string folder(folder_of(target));
    std::string temporary;
    Fd file;
    for (unsigned attempt = 0; !file; ++attempt) {
        temporary = folder + '/' + std::string(unfinished) + std::to_string(getpid()) + '-' +
                    std::to_string(attempt);
        file.reset(open(temporary.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0666));
        if (file) {
            break;
        }
        const int error = errno;
        if (error == ENOENT && attempt == 0) {
            if (const int code = make_folders(folder); code != 0) {
                return failed(code);
            }
        } else if (error != EEXIST) {
            return failed(error);
        }
    }
    const auto give_up = [&](int code) {
        unlink(temporary.c_str());
        return failed(code);
    };
    if (exists && fchmod(file.get(), info.st_mode & 07777) != 0) {
        return give_up(errno);
    }
    while (!text.empty()) {
        const auto size = write(file.get(), text.data(), text.size());
        if (size > 0) {
            text.remove_prefix(static_cast<std::size_t>(size));
        } else if (size == 0 || errno != EINTR) {
            return give_up(size == 0 ? EIO : errno);
        }
    }
    if (fsync(file.get()) != 0 || rename(temporary.c_str(), target.c_str()) != 0) {
        return give_up(errno);
    }
    remove_unfinished(folder);
    return {};
}

Result<void> update_file(const std::string &path, const FileChange &change, std::size_t limit,
                         Loop::Duration patience) {
    const std::string name = path + ".lock";
    const auto open_lock = [&] {
        return open(name.c_str(), O_RDWR | O_CREAT | O_CLOEXEC | O_NOFOLLOW, 0600);
    };
    Fd lock(open_lock());
    if (!lock && errno == ENOENT && make_folders(std::string(folder_of(path))) == 0) {
        lock.reset(open_lock());
    }
    // Where locks are impossible, saving without one is better than not saving.
    const auto start = Loop::Clock::now();
    while (lock && flock(lock.get(), LOCK_EX | LOCK_NB) != 0) {
        if (errno != EWOULDBLOCK && errno != EINTR) {
            break;
        }
        if (Loop::Clock::now() - start >= patience) {
            return failure("Could not write " + path + ": another program keeps it locked",
                           EWOULDBLOCK);
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    const auto text = change(read_file(path, limit));
    return text ? write_file(path, *text) : std::unexpected(text.error());
}

namespace {

// Where a path leads, without links and dots. This may wait for a drive.
std::string real_path(const std::string &path, int links = 0) {
    const std::unique_ptr<char, decltype([](char *text) { free(text); })> real(
        realpath(path.c_str(), nullptr));
    if (real) {
        return real.get();
    }
    const std::string folder(folder_of(path));
    if (folder == path) {
        return path;
    }
    // It does not exist yet, but maybe a link that leads there does.
    if (const auto target = link_target(path); target && links < max_links) {
        return real_path(target->starts_with('/') ? *target : folder + '/' + *target, links + 1);
    }
    auto result = real_path(folder, links);
    if (const auto name = path.substr(path.rfind('/') + 1); !is_dots(name)) {
        result += (result.ends_with('/') ? "" : "/") + name;
    }
    return result;
}

// Whether two paths can lead to the same file, although their names differ.
bool may_be_same(const Destination &a, const Destination &b) {
    const auto anywhere = [](const Destination &one) { return !one.certain && one.drive.empty(); };
    return a.path == b.path || anywhere(a) || anywhere(b) ||
           ((!a.certain || !b.certain) && a.drive == b.drive);
}

// Several processes can be about to write the same file, also one that an earlier
// Minnow has left behind. They take turns in the order in which they were started,
// so that the newest text wins. Each has a file here with a lock on it, and waits
// for those before it. The lock is gone when its process is, whatever happens. Then
// the file means nothing any more, and the next one that waits removes it.
//
// Another name for the same file has to wait too, so what counts is where the path
// leads. A link can change, so whoever writes to the same path always waits as well.
//
// The kernel may not remember where a path leads, and the shell cannot wait for the
// answer. Then the file here says so, and everybody who comes later waits until the
// process has found out. If a network drive does not answer that, only those who write
// to the same drive go on waiting.
class Turn {
  public:
    Turn(const std::string &path, const Destination &where) : path_(path), known_(where.certain) {
        const char *const runtime = std::getenv("XDG_RUNTIME_DIR");
        if (!runtime || *runtime != '/') {
            return;
        }
        folder_ = runtime + std::string("/minnow/writing");
        std::array<char, 64> text;
        // The clock is the same for all processes and never goes back.
        timespec now{};
        clock_gettime(CLOCK_BOOTTIME, &now);
        static std::uint64_t last = 0;
        last = std::max(last + 1, static_cast<std::uint64_t>(now.tv_sec) * 1'000'000'000U +
                                      static_cast<std::uint64_t>(now.tv_nsec));
        std::snprintf(text.data(), text.size(), "%020llu-%d", static_cast<unsigned long long>(last),
                      getpid());
        ticket_ = text.data();
        groups_.push_back(group_of(path));
        if (const auto group = group_of(where.path); group != groups_.front()) {
            groups_.push_back(group);
        }
        drive_ = where.drive;
    }

    // Only one with this has a place that others respect.
    void take() {
        if (groups_.empty() || make_folders(folder_) != 0) {
            return;
        }
        // It gets its name once it is locked, or another Minnow could take it for
        // one that is left over.
        lock_.reset(open(folder_.c_str(), O_RDWR | O_TMPFILE | O_CLOEXEC, 0600));
        if (lock_ && (flock(lock_.get(), LOCK_EX | LOCK_NB) != 0 ||
                      (!known_ && !lock_search(lock_, F_WRLCK, false)))) {
            lock_.reset();
        }
        if (lock_ && ((!known_ && !add_name(searching)) ||
                      !std::ranges::all_of(
                          groups_, [this](const std::string &group) { return add_name(group); }))) {
            done();
            lock_.reset();
        }
    }
    int lock() const noexcept { return lock_.get(); }
    // Another process has it now.
    void pass_on() noexcept { lock_.reset(); }

    // Finds out where the path leads, and then waits for all that came before. For use
    // in an errand.
    void wait() {
        if (groups_.empty()) {
            return;
        }
        if (!known_) {
            find_file();
        }
        // One that finds its file gets the new name before it loses the old one, up to
        // two times. Whoever reads the folder meanwhile can miss both.
        for (int empty = 0; empty < 3;) {
            const auto names = earlier();
            empty = names.empty() ? empty + 1 : 0;
            for (const auto &name : names) {
                if (!is_over(name, true)) {
                    std::this_thread::sleep_for(std::chrono::milliseconds(10));
                }
            }
        }
    }
    // Whether one that came before is still at work, or may be.
    bool must_wait() const {
        for (int i = 0; i < 3; ++i) {
            if (!std::ranges::all_of(
                    earlier(), [this](const std::string &name) { return is_over(name, false); })) {
                return true;
            }
        }
        return false;
    }
    void done() const {
        unlink(name_in(searching).c_str());
        for (const auto &group : groups_) {
            unlink(name_in(group).c_str());
        }
    }

  private:
    // Of one that does not know its file yet. As long as the others.
    static constexpr std::string_view searching = "not-yet-known----";
    // How long the others wait for that, in milliseconds.
    static constexpr int search_patience = 500;

    static std::string group_of(const std::string &name) {
        std::array<char, 32> text;
        std::snprintf(text.data(), text.size(), "%016zx-", std::hash<std::string>{}(name));
        return text.data();
    }
    std::string name_in(std::string_view group) const {
        return folder_ + '/' + std::string(group) + ticket_;
    }
    bool add_name(std::string_view group) const {
        const auto open_file = "/proc/self/fd/" + std::to_string(lock_.get());
        return linkat(AT_FDCWD, open_file.c_str(), AT_FDCWD, name_in(group).c_str(),
                      AT_SYMLINK_FOLLOW) == 0 ||
               errno == EEXIST;
    }
    // A second lock on the same file, held only during the search. The process that looks
    // holds the first byte, its helper the second one, and the others wait for both.
    enum class Holder : std::uint8_t { writer, helper, both };
    static bool lock_search(const Fd &file, short type, bool patient,
                            Holder holder = Holder::writer) {
        struct flock lock{};
        lock.l_type = type;
        lock.l_whence = SEEK_SET;
        lock.l_start = holder == Holder::helper ? 1 : 0;
        lock.l_len = holder == Holder::both ? 2 : 1;
        int result = 0;
        do {
            result = fcntl(file.get(), patient ? F_OFD_SETLKW : F_OFD_SETLK, &lock);
        } while (result != 0 && errno == EINTR);
        return result == 0;
    }

    // Returns whether others can see it there.
    bool join(const std::string &group) {
        if (!std::ranges::contains(groups_, group)) {
            groups_.push_back(group);
        }
        return !lock_ || add_name(group);
    }
    void end_search() const {
        if (lock_) {
            unlink(name_in(searching).c_str());
            lock_search(lock_, F_UNLCK, false);
        }
    }
    // Everybody waits for this. If the answer takes long, a helper tells them that only
    // those who write to the same drive have to. Asking in another process instead would
    // leave two of them waiting for the drive, and not even SIGKILL ends them. The helper
    // takes over the lock of the search, so that nobody waits for the drive if it is
    // killed.
    void find_file() {
        std::array<int, 2> told{-1, -1};
        std::array<int, 2> heard{-1, -1};
        Fd told_end, heard_end;
        pid_t helper = -1;
        if (pipe2(told.data(), O_CLOEXEC) == 0) {
            told_end.reset(told[1]);
            const Fd answer(told[0]);
            if (pipe2(heard.data(), O_CLOEXEC) == 0) {
                heard_end.reset(heard[0]);
                const Fd report(heard[1]);
                helper = fork();
                if (helper == 0) {
                    told_end.reset();
                    heard_end.reset();
                    tell_after_patience(answer, report);
                }
            }
        }
        char ready = 0;
        ssize_t size = 0;
        while (helper > 0 && (size = read(heard_end.get(), &ready, 1)) < 0 && errno == EINTR) {
        }
        if (size == 1) {
            lock_search(lock_, F_UNLCK, false);
        }
        const auto file = real_path(path_);
        // Before the helper ends, so that the others always have something to wait for.
        const bool joined = join(group_of(file));
        if (!joined) {
            lock_search(lock_, F_WRLCK, false);
        }
        told_end.reset();
        if (helper > 0) {
            while (waitpid(helper, nullptr, 0) < 0 && errno == EINTR) {
            }
            std::array<char, 256> drive{};
            // It may have joined the group of the drive.
            if (const auto size = read(heard_end.get(), drive.data(), drive.size()); size > 0) {
                const auto group = group_of(std::string(drive.data(), size));
                if (!std::ranges::contains(groups_, group)) {
                    groups_.push_back(group);
                }
            }
        }
        drive_ = destination(path_).drive;
        known_ = true;
        if (joined) {
            end_search();
        }
    }
    [[noreturn]] void tell_after_patience(const Fd &answer, const Fd &report) {
        const Fd own(
            open(("/proc/self/fd/" + std::to_string(lock_.get())).c_str(), O_RDWR | O_CLOEXEC));
        if (!own || !lock_search(own, F_WRLCK, false, Holder::helper) ||
            write(report.get(), "+", 1) != 1) {
            _exit(0);
        }
        pollfd end{.fd = answer.get(), .events = POLLIN, .revents = 0};
        int result = 0;
        while ((result = poll(&end, 1, search_patience)) < 0 && errno == EINTR) {
        }
        if (result == 0) {
            // Only what the kernel remembers, so this never waits for the drive.
            const auto drive = destination(path_).drive;
            // Before the name exists, so that the other process removes it in any case.
            if (!drive.empty() &&
                write(report.get(), drive.data(), drive.size()) ==
                    static_cast<ssize_t>(drive.size()) &&
                join(group_of(drive))) {
                end_search();
                _exit(0);
            }
            // Without a drive the disk is only slow, and everybody waits as before.
            while (poll(&end, 1, -1) < 0 && errno == EINTR) {
            }
        }
        _exit(0);
    }

    // Whether another one is at its end, or has found its file if that is what its name
    // is about. Then nobody needs the name any more.
    bool is_over(const std::string &name, bool patient) const {
        const auto path = folder_ + '/' + name;
        const Fd other(open(path.c_str(), O_RDWR | O_CLOEXEC));
        if (!other) {
            return errno == ENOENT;
        }
        if (name.starts_with(searching)) {
            if (!lock_search(other, F_RDLCK, patient, Holder::both)) {
                return false;
            }
        } else {
            while (flock(other.get(), LOCK_SH | (patient ? 0 : LOCK_NB)) != 0) {
                if (errno != EINTR) {
                    return false;
                }
            }
        }
        unlink(path.c_str());
        return true;
    }
    std::vector<std::string> earlier() const {
        std::vector<std::string> names;
        const auto drive = drive_.empty() ? std::string() : group_of(drive_);
        const std::unique_ptr<DIR, decltype([](DIR *dir) { closedir(dir); })> entries(
            groups_.empty() ? nullptr : opendir(folder_.c_str()));
        while (const auto *entry = entries ? readdir(entries.get()) : nullptr) {
            const std::string_view name(entry->d_name);
            if (name.size() <= searching.size() || name.substr(searching.size()) >= ticket_) {
                continue;
            }
            const auto group = name.substr(0, searching.size());
            if (!known_ || group == searching || group == drive ||
                std::ranges::contains(groups_, group)) {
                names.emplace_back(name);
            }
        }
        return names;
    }

    std::string path_;
    std::string folder_;
    // One for the path, and one for the file if that has another name.
    std::vector<std::string> groups_;
    std::string drive_;
    std::string ticket_;
    Fd lock_;
    // Whether it is certain which file it is.
    bool known_;
};

} // namespace

bool still_written(const std::string &path) {
    return Turn(path, destination(path)).must_wait();
}

void wait_for_writers(const std::string &path) {
    Turn(path, destination(path)).wait();
}

struct FileWriter::Job {
    Job(FileWriter &writer, std::string path, Destination where)
        : path(std::move(path)), where(std::move(where)),
          slow(writer.loop_, [this, &writer] { writer.late(*this); }) {}

    bool same_file(const std::string &other_path, const Destination &other) const {
        return path == other_path || where.path == other.path;
    }
    bool may_be_same_file(const Job &other) const {
        return path == other.path || may_be_same(where, other.where);
    }
    // The kernel may have learned more in the meantime.
    void look_again() {
        if (!where.certain) {
            where = destination(path);
        }
    }

    std::string path;
    Destination where;
    std::function<Result<void>(const std::string &path)> work;
    std::vector<Done> done;
    Errand errand;
    Loop::Timer slow;
    bool started = false;
    // It takes so long that others do not wait for it.
    bool overtaken = false;
};

namespace {

constexpr auto overtaken_after = std::chrono::seconds(1);
// Several writers may end one after another, and after a few seconds Minnow ends
// itself by force. Whatever is late is still written.
constexpr auto patience_at_end = std::chrono::milliseconds(1500);

} // namespace

FileWriter::FileWriter(Loop &loop) : loop_(loop) {}

FileWriter::~FileWriter() {
    ending_ = true;
    for (auto &job : jobs_) {
        job.done.clear();
    }
    // Each process waits for those before it, so all of them can start now.
    start_next();
    const auto until = Loop::Clock::now() + patience_at_end;
    for (auto job = jobs_.begin(); job != jobs_.end();) {
        // One that has finished is gone afterwards.
        const auto next = std::next(job);
        job->errand.wait(until);
        job = next;
    }
}

void FileWriter::write(std::string path, std::string text, Done done) {
    add(
        std::move(path),
        [text = std::move(text)](const std::string &where) { return write_file(where, text); },
        std::move(done));
}

void FileWriter::update(std::string path, FileChange change, std::size_t limit, Done done) {
    add(
        std::move(path),
        [change = std::move(change), limit](const std::string &where) {
            return update_file(where, change, limit);
        },
        std::move(done));
}

void FileWriter::add(std::string path, std::function<Result<void>(const std::string &path)> work,
                     Done done) {
    auto where = destination(path);
    auto job = std::ranges::find_if(
        jobs_, [&](const Job &other) { return !other.started && other.same_file(path, where); });
    if (job == jobs_.end()) {
        job = jobs_.emplace(jobs_.end(), *this, std::move(path), std::move(where));
    } else {
        // The newer text has its turn after those that came in between, because one of
        // them may turn out to be for the same file.
        jobs_.splice(jobs_.end(), jobs_, job);
    }
    if (!job->slow.running()) {
        // It is new, or has already told everybody that the drive does not answer.
        job->slow.start(give_up_after);
    }
    job->work = std::move(work);
    if (done) {
        job->done.push_back(std::move(done));
    }
    start_next();
}

void FileWriter::start_next() {
    for (auto job = jobs_.begin(); job != jobs_.end(); ++job) {
        if (job->started) {
            continue;
        }
        job->look_again();
        const bool blocked =
            std::ranges::any_of(jobs_,
                                [&](const Job &other) {
                                    return other.started &&
                                           (!other.overtaken ||
                                            other.same_file(job->path, job->where));
                                }) ||
            std::any_of(jobs_.begin(), job, [&](const Job &earlier) {
                return !earlier.started && earlier.may_be_same_file(*job);
            });
        if (ending_ || !blocked) {
            start(*job);
        }
    }
}

void FileWriter::start(Job &job) {
    job.started = true;
    job.slow.start(overtaken_after);
    Turn turn(job.path, job.where);
    turn.take();
    // Without a place for locks, those of this Minnow still take turns. When it ends,
    // one can start while the one before it is at work.
    Fd before;
    if (turn.lock() < 0) {
        for (auto &other : jobs_) {
            if (&other != &job && other.started) {
                other.look_again();
                if (other.may_be_same_file(job) && other.errand.running()) {
                    before = other.errand.process(); // the last one counts
                }
            }
        }
    }
    job.errand = Errand(
        loop_,
        {.path = job.path,
         .work =
             [&job, &turn, &before, shell = getpid()](const Errand::Send &send) {
                 pollfd end{.fd = before.get(), .events = POLLIN, .revents = 0};
                 bool my_turn = true;
                 if (getpid() != shell) {
                     turn.wait();
                     while (before && poll(&end, 1, -1) < 0 && errno == EINTR) {
                     }
                 } else {
                     // The shell has to do this itself, and must not wait.
                     my_turn = !turn.must_wait() && (!before || poll(&end, 1, 0) > 0);
                 }
                 const auto result =
                     my_turn ? job.work(job.path)
                             : failure("Could not write " + job.path +
                                           ": an older text is still being written, and no "
                                           "process could be started to wait for that",
                                       EAGAIN);
                 turn.done();
                 send(pack(result.transform([] { return std::string(); })));
             },
         .answer =
             [this, &job](const std::vector<std::string> &messages) {
                 finished(job,
                          messages.empty()
                              ? failure("Could not write " + job.path + ": it was stopped")
                              : unpack_result(messages.front()).transform([](const auto &) {}));
             },
         .keep = before ? before.get() : turn.lock(),
         .must_finish = true});
    turn.pass_on();
}

void FileWriter::late(Job &job) {
    if (job.started && !job.overtaken) {
        job.overtaken = true;
        job.slow.start(give_up_after - overtaken_after);
        // So that it goes on even if Minnow crashes.
        Errand::leave_service({});
        start_next();
        return;
    }
    const auto done = std::exchange(job.done, {});
    const Result<void> result =
        failure("Could not write " + job.path + ": the drive does not answer", ETIMEDOUT);
    // The callbacks may write again, or destroy this.
    for (const auto &callback : done) {
        callback(result);
    }
}

void FileWriter::finished(Job &job, Result<void> result) {
    const auto done = std::move(job.done);
    jobs_.remove_if([&](const Job &other) { return &other == &job; });
    start_next();
    // The callbacks may write again, or destroy this.
    for (const auto &callback : done) {
        callback(result);
    }
}

namespace {

// Something happened to the file or folder itself.
constexpr std::uint32_t self_events = IN_MOVE_SELF | IN_DELETE_SELF;
constexpr std::uint32_t arrival_events = IN_CREATE | IN_MOVED_TO;
constexpr std::uint32_t file_events = IN_MODIFY | IN_CLOSE_WRITE | IN_ATTRIB;
constexpr std::uint32_t folder_events =
    IN_CREATE | IN_DELETE | IN_MOVED_FROM | IN_MOVED_TO | IN_CLOSE_WRITE;
constexpr std::uint32_t lost_events = IN_IGNORED | IN_UNMOUNT;

// Identifies what a path leads to. Two different states never compare equal.
struct Identity {
    bool exists = false;
    dev_t device = 0;
    ino_t inode = 0;
    off_t size = 0;
    timespec written{};
    timespec changed{};

    // Asks the drive, which may take a while.
    static Identity of(const std::string &path) {
        struct stat info{};
        if (stat(path.c_str(), &info) != 0) {
            return {};
        }
        return {true, info.st_dev, info.st_ino, info.st_size, info.st_mtim, info.st_ctim};
    }
    bool same_file(const Identity &other) const {
        return exists == other.exists && device == other.device && inode == other.inode;
    }
    bool same_content(const Identity &other) const {
        const auto same = [](const timespec &a, const timespec &b) {
            return a.tv_sec == b.tv_sec && a.tv_nsec == b.tv_nsec;
        };
        return same_file(other) && size == other.size && same(written, other.written) &&
               same(changed, other.changed);
    }
};

// Events from one inotify watch that matter to a path.
struct Need {
    int id;
    std::uint32_t events;
    std::string name; // only events about this name, if not empty
};

struct Way {
    std::vector<Need> needs;
    int error = 0;
    // Only the drive knows how it goes on.
    bool away = false;

    bool add(int inotify, const std::string &where, std::uint32_t events, std::string name = {}) {
        const int id = inotify_add_watch(inotify, where.c_str(),
                                         events | IN_DONT_FOLLOW | IN_MASK_ADD | IN_EXCL_UNLINK);
        if (id >= 0) {
            needs.push_back({id, events, std::move(name)});
        } else if (errno == ENOSPC || errno == ENOMEM) {
            error = errno;
        }
        return error == 0;
    }
};

// Walks along the path and watches each part of it for being replaced, and the
// end for changes. If a part is missing, the folder where it should be is
// watched instead. The shell itself is not patient and stops at a drive that
// could make it wait.
Way walk(int inotify, const std::string &path, bool folder, bool patient) {
    Way way;
    std::string at = "/";
    std::string rest = path;
    int links = 0;
    while (!rest.empty()) {
        const auto slash = rest.find('/');
        const auto name = rest.substr(0, slash);
        const auto after = slash == std::string::npos ? std::string() : rest.substr(slash + 1);
        if (is_dots(name)) {
            rest = after;
            continue;
        }
        const auto next = (at == "/" ? at : at + '/') + name;
        if (!patient && reach(next, false) == Reach::away) {
            way.away = true;
            return way;
        }
        // Watch first and look second, so that no change goes unnoticed in between.
        if (!way.add(inotify, next, self_events)) {
            return way;
        }
        struct stat info{};
        if (lstat(next.c_str(), &info) != 0) {
            if (errno != ENOENT || !way.add(inotify, at, arrival_events, name) ||
                lstat(next.c_str(), &info) != 0) {
                return way;
            }
            continue;
        }
        if (S_ISLNK(info.st_mode)) {
            way.add(inotify, next, IN_ATTRIB);
            const auto target = link_target(next);
            if (way.error != 0 || !target || ++links > max_links) {
                return way;
            }
            if (target->starts_with('/')) {
                at = "/";
            }
            rest = *target + '/' + after;
            continue;
        }
        at = next;
        rest = after;
        if (!S_ISDIR(info.st_mode)) {
            way.add(inotify, at, file_events);
            return way;
        }
    }
    if (folder) {
        way.add(inotify, at, folder_events);
    }
    return way;
}

std::string pack(const Way &way, const Identity &identity) {
    Packer packer;
    packer.add(way.error).add(static_cast<std::uint32_t>(way.needs.size()));
    for (const auto &need : way.needs) {
        packer.add(need.id).add(need.events).add(need.name);
    }
    packer.add(std::string_view(reinterpret_cast<const char *>(&identity), sizeof(identity)));
    return packer.take();
}

std::pair<Way, Identity> unpack_way(std::string_view message) {
    std::pair<Way, Identity> result;
    auto &[way, identity] = result;
    Unpacker from(message);
    way.error = from.number<int>();
    way.needs.resize(from.number<std::uint32_t>());
    for (auto &need : way.needs) {
        need.id = from.number<int>();
        need.events = from.number<std::uint32_t>();
        need.name = from.text();
    }
    if (const auto bytes = from.text(); bytes.size() == sizeof(identity)) {
        std::memcpy(&identity, bytes.data(), sizeof(identity));
    }
    return result;
}

} // namespace

// One inotify watch. Several paths can share it.
struct FileWatcher::Node {
    int id;
    int users;
};

struct FileWatcher::Watch::Entry : std::enable_shared_from_this<Entry> {
    Entry(FileWatcher &watcher, std::string path, bool folder, std::function<void()> changed,
          Loop::Duration settle)
        : watcher(&watcher), path(std::move(path)), changed(std::move(changed)), settle(settle),
          timer(watcher.loop_, [this] { settled(); }), folder(folder) {}

    void take(std::vector<Need> found) {
        for (const auto &need : found) {
            watcher->use(need.id);
        }
        for (const auto &need : std::exchange(needs, std::move(found))) {
            watcher->release(need.id);
        }
        watcher->remove_unused();
    }

    // Finds out what to watch. Returns an errno value.
    int resolve() {
        auto way = walk(watcher->fd_.get(), path, folder, false);
        take(std::move(way.needs));
        walking = way.away;
        if (walking) {
            ask(true);
        } else {
            errand = {}; // it took another way
        }
        return way.error;
    }

    // Lets another process look at the path, and also walk along it. inotify
    // belongs to both processes, so what one adds, the other one hears.
    void ask(bool walk_too) {
        errand = Errand(watcher->loop_,
                        {.path = path,
                         .work =
                             [this, walk_too, inotify = watcher->fd_.get()](const auto &send) {
                                 const auto way =
                                     walk_too ? walk(inotify, path, folder, true) : Way();
                                 send(pack(way, Identity::of(path)));
                             },
                         .answer =
                             [this, walk_too](const auto &messages) {
                                 if (!messages.empty()) {
                                     answered(messages.front(), walk_too);
                                 }
                             },
                         .keep = watcher->fd_.get()});
    }

    void answered(const std::string &message, bool walked) {
        auto [way, now] = unpack_way(message);
        if (walked) {
            take(std::move(way.needs));
            walking = false;
            if (std::exchange(watcher->missed_, false)) {
                static_cast<void>(resolve());
                if (walking) {
                    return;
                }
            }
        }
        if (std::exchange(again, false)) {
            timer.start(settle);
        }
        if (waiting) {
            identity = now;
            return;
        }
        // Nobody knows what happened before the watches were there.
        written |= walked;
        compare(now);
    }

    // Returns whether the event is about this path.
    void handle(const inotify_event &event, std::string_view name) {
        for (const auto &need : needs) {
            if (need.id != event.wd || (!need.name.empty() && need.name != name) ||
                (event.mask & (need.events | lost_events)) == 0) {
                continue;
            }
            moved |= !need.name.empty() || (event.mask & (self_events | lost_events)) != 0 ||
                     (event.mask & IN_ATTRIB) != 0;
            written |= (event.mask & IN_MODIFY) != 0 ||
                       (folder && need.events == folder_events && !name.empty());
            touched = true;
        }
    }

    // Called after a batch of events.
    void follow_up() {
        if (std::exchange(moved, false)) {
            // If there are no watches left, the ones that remain still help.
            static_cast<void>(resolve());
            if (walking) {
                touched = false;
                return; // the answer tells what has changed
            }
        }
        if (!std::exchange(touched, false)) {
            return;
        }
        const auto now = Loop::Clock::now();
        if (!timer.running()) {
            latest = now + settle * 10;
        }
        timer.start(std::min<Loop::Duration>(settle, latest - now));
    }

    void settled() {
        if (errand.running()) {
            again = true;
            return;
        }
        switch (reach(path)) {
        case Reach::ready:
            compare(Identity::of(path));
            break;
        case Reach::nothing:
            compare({});
            break;
        case Reach::away:
            ask(false);
        }
    }

    void compare(const Identity &now) {
        const bool same = folder ? now.same_file(identity) : now.same_content(identity);
        identity = now;
        if (same && !written) {
            return;
        }
        written = false;
        const auto callback = changed;
        callback();
    }

    FileWatcher *watcher; // null once it is gone
    std::string path;
    std::function<void()> changed;
    Loop::Duration settle;
    Loop::Timer timer;
    Loop::Clock::time_point latest{};
    Identity identity;
    std::vector<Need> needs;
    Errand errand;
    bool folder;
    bool waiting = false; // somebody waits for the errand
    bool walking = false; // the errand looks for what to watch
    bool again = false;   // something happened while the errand was on its way
    bool touched = false;
    bool moved = false;   // the path may lead elsewhere now
    bool written = false; // the content changed for certain
};

FileWatcher::Watch &FileWatcher::Watch::operator=(Watch &&other) noexcept {
    if (this != &other) {
        const Watch old(std::exchange(entry_, std::move(other.entry_)));
    }
    return *this;
}

FileWatcher::Watch::~Watch() {
    if (!entry_) {
        return;
    }
    entry_->timer.stop();
    entry_->errand = {};
    if (auto *watcher = entry_->watcher) {
        entry_->take({});
        std::erase(watcher->entries_, entry_);
        watcher->close_if_unused();
    }
}

FileWatcher::FileWatcher(Loop &loop) : loop_(loop) {}

FileWatcher::~FileWatcher() {
    for (const auto &entry : entries_) {
        entry->timer.stop();
        entry->errand = {};
        entry->watcher = nullptr;
    }
}

Result<FileWatcher::Watch> FileWatcher::file(std::string path, std::function<void()> changed,
                                             Loop::Duration settle) {
    return add(std::move(path), false, std::move(changed), settle);
}

Result<FileWatcher::Watch> FileWatcher::folder(std::string path, std::function<void()> changed,
                                               Loop::Duration settle) {
    return add(std::move(path), true, std::move(changed), settle);
}

Result<FileWatcher::Watch> FileWatcher::add(std::string path, bool folder,
                                            std::function<void()> changed, Loop::Duration settle) {
    if (path.empty() || path.contains('\0')) {
        return failure("Could not watch a file: the path is not valid", EINVAL);
    }
    if (!path.starts_with('/')) {
        const std::unique_ptr<char, decltype([](char *text) { free(text); })> here(
            getcwd(nullptr, 0));
        path = std::string(here ? here.get() : "") + '/' + path;
    }
    if (auto opened = open(); !opened) {
        return std::unexpected(std::move(opened.error()));
    }
    auto entry = std::make_shared<Watch::Entry>(*this, std::move(path), folder, std::move(changed),
                                                std::max(settle, Loop::Duration::zero()));
    entries_.push_back(entry);
    Watch watch(entry);
    const int error = entry->resolve();
    entry->waiting = true;
    entry->errand.wait();
    entry->waiting = false;
    if (error != 0) {
        return failure("Could not watch " + entry->path +
                           (error == ENOSPC ? ": too many files are being watched. The limit is "
                                              "fs.inotify.max_user_watches"
                                            : std::string(": ") + std::strerror(error)),
                       error);
    }
    if (reach(entry->path) == Reach::ready) {
        entry->identity = Identity::of(entry->path);
    }
    return watch;
}

void FileWatcher::use(int id) {
    const auto node = std::ranges::find(nodes_, id, &Node::id);
    if (node == nodes_.end()) {
        nodes_.push_back({id, 1});
    } else {
        ++node->users;
    }
}

void FileWatcher::release(int id) {
    if (const auto node = std::ranges::find(nodes_, id, &Node::id); node != nodes_.end()) {
        --node->users;
    }
}

bool FileWatcher::asking() const {
    return std::ranges::any_of(entries_, [](const auto &entry) { return entry->errand.running(); });
}

// As long as another process walks along a path, it may just have found one of
// these useful.
void FileWatcher::remove_unused() {
    if (asking()) {
        return;
    }
    std::erase_if(nodes_, [this](const Node &node) {
        if (node.users == 0) {
            inotify_rm_watch(fd_.get(), node.id);
        }
        return node.users == 0;
    });
}

Result<void> FileWatcher::open() {
    if (fd_) {
        return {};
    }
    fd_.reset(inotify_init1(IN_NONBLOCK | IN_CLOEXEC));
    if (!fd_) {
        return system_failure("Could not watch files", errno);
    }
    auto watch = loop_.watch(fd_.get(), EPOLLIN, [this](auto) { ready(); });
    if (!watch) {
        fd_.reset();
        return std::unexpected(std::move(watch.error()));
    }
    loop_watch_ = std::move(*watch);
    return {};
}

void FileWatcher::ready() {
    alignas(inotify_event) std::array<char, 16384> buffer;
    // Level-triggered: whatever is left after one read comes in the next turn.
    const auto size = read(fd_.get(), buffer.data(), buffer.size());
    for (ssize_t at = 0; at < size;) {
        inotify_event event;
        std::memcpy(&event, buffer.data() + at, sizeof(event));
        // The name is padded with zeros.
        const std::string_view name(event.len > 0 ? buffer.data() + at + sizeof(event) : "");
        at += static_cast<ssize_t>(sizeof(event) + event.len);
        if (event.wd >= 0 && (event.mask & IN_IGNORED) == 0 &&
            !std::ranges::contains(nodes_, event.wd, &Node::id)) {
            if (asking()) {
                missed_ = true;
            } else {
                // From a process that was stopped before it could tell.
                inotify_rm_watch(fd_.get(), event.wd);
            }
        }
        for (const auto &entry : entries_) {
            if ((event.mask & IN_Q_OVERFLOW) != 0) {
                entry->touched = entry->moved = entry->written = true;
            } else {
                entry->handle(event, name);
            }
        }
        if ((event.mask & IN_IGNORED) != 0) {
            std::erase_if(nodes_, [id = event.wd](const Node &node) { return node.id == id; });
        }
    }
    for (const auto &entry : entries_) {
        entry->follow_up();
    }
}

void FileWatcher::close_if_unused() {
    if (entries_.empty()) {
        loop_watch_ = {};
        fd_.reset();
        nodes_.clear();
    }
}

} // namespace minnow
