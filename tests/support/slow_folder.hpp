#pragma once

#include "base/fd.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <cerrno>
#include <chrono>
#include <cstdint>
#include <cstring>
#include <dirent.h>
#include <fcntl.h>
#include <linux/fuse.h>
#include <memory>
#include <mutex>
#include <poll.h>
#include <string>
#include <sys/eventfd.h>
#include <sys/stat.h>
#include <sys/uio.h>
#include <thread>
#include <unistd.h>
#include <utility>
#include <vector>

namespace minnow::testing {

// Lets a FUSE file system show a real folder, as slowly as a test wants. Whoever
// waits for it cannot be stopped, not even with SIGKILL.
class SlowFolder {
  public:
    // The connection has to stay open for as long as this exists.
    SlowFolder(int connection, std::string folder)
        : connection_(connection), stop_(eventfd(0, EFD_CLOEXEC)), paths_{"", std::move(folder)},
          thread_([this] { run(); }) {}
    ~SlowFolder() {
        const std::uint64_t one = 1;
        static_cast<void>(write(stop_.get(), &one, sizeof(one)));
        thread_.join();
    }
    SlowFolder(const SlowFolder &) = delete;
    SlowFolder &operator=(const SlowFolder &) = delete;

    // How long each answer takes.
    std::atomic<std::chrono::milliseconds> delay{};
    // The kernel remembers for a minute which files do not exist, as with NFS.
    std::atomic<bool> remember_missing = false;

    // From now on, nothing gets an answer.
    void hang() { hanging_ = true; }
    // Everybody who waits gets an answer.
    void go_on() {
        const std::lock_guard lock(mutex_);
        hanging_ = false;
        for (const auto &request : std::exchange(kept_, {})) {
            answer(request);
        }
    }
    std::size_t waiting() {
        const std::lock_guard lock(mutex_);
        return kept_.size();
    }

  private:
    using Message = std::vector<char>;
    // Later versions of the protocol have a longer one.
    using Opened = std::array<char, 16>;

    template <typename Body> static Body part(const Message &message, std::size_t at) {
        Body body{};
        std::memcpy(&body, message.data() + at, std::min(sizeof(body), message.size() - at));
        return body;
    }

    void run() {
        std::vector<char> buffer(std::size_t{1} << 20);
        for (;;) {
            std::array<pollfd, 2> watched{{{.fd = connection_, .events = POLLIN, .revents = 0},
                                           {.fd = stop_.get(), .events = POLLIN, .revents = 0}}};
            poll(watched.data(), watched.size(), -1);
            if (watched[1].revents != 0 || (watched[0].revents & POLLIN) == 0) {
                return;
            }
            const auto size = read(connection_, buffer.data(), buffer.size());
            if (size < static_cast<ssize_t>(sizeof(fuse_in_header))) {
                continue;
            }
            Message message(buffer.begin(), buffer.begin() + size);
            std::this_thread::sleep_for(delay.load());
            const std::lock_guard lock(mutex_);
            if (hanging_ && part<fuse_in_header>(message, 0).opcode != FUSE_INIT) {
                kept_.push_back(std::move(message));
            } else {
                answer(message);
            }
        }
    }

    void send(std::uint64_t unique, int error, const void *data = nullptr,
              std::size_t size = 0) const {
        fuse_out_header out{.len = static_cast<std::uint32_t>(sizeof(out) + size),
                            .error = -error,
                            .unique = unique};
        const std::array<iovec, 2> parts{{{.iov_base = &out, .iov_len = sizeof(out)},
                                          {.iov_base = const_cast<void *>(data), .iov_len = size}}};
        static_cast<void>(writev(connection_, parts.data(), size > 0 ? 2 : 1));
    }

    std::uint64_t node(const std::string &path) {
        const auto known = std::ranges::find(paths_, path);
        const auto number = known - paths_.begin();
        if (known == paths_.end()) {
            paths_.push_back(path);
        }
        return static_cast<std::uint64_t>(number);
    }

    static int attributes(const std::string &path, std::uint64_t node, fuse_attr &into) {
        struct stat info{};
        if (lstat(path.c_str(), &info) != 0) {
            return errno;
        }
        into.ino = node;
        into.size = static_cast<std::uint64_t>(info.st_size);
        into.atime = static_cast<std::uint64_t>(info.st_atim.tv_sec);
        into.mtime = static_cast<std::uint64_t>(info.st_mtim.tv_sec);
        into.ctime = static_cast<std::uint64_t>(info.st_ctim.tv_sec);
        into.mtimensec = static_cast<std::uint32_t>(info.st_mtim.tv_nsec);
        into.ctimensec = static_cast<std::uint32_t>(info.st_ctim.tv_nsec);
        into.mode = info.st_mode;
        into.nlink = 1;
        into.blksize = 4096;
        return 0;
    }

    int entry(const std::string &path, fuse_entry_out &out) {
        const int error = attributes(path, 0, out.attr);
        if (error == 0) {
            out.nodeid = out.attr.ino = node(path);
        }
        return error;
    }

    void answer_entry(std::uint64_t unique, const std::string &path) {
        fuse_entry_out out{};
        int error = entry(path, out);
        if (error == ENOENT && remember_missing) {
            out = {};
            out.entry_valid = 60;
            error = 0;
        }
        send(unique, error, &out, error == 0 ? sizeof(out) : 0);
    }

    void answer(const Message &message) {
        const auto in = part<fuse_in_header>(message, 0);
        constexpr auto start = sizeof(fuse_in_header);
        const std::string path = in.nodeid < paths_.size() ? paths_[in.nodeid] : "";
        const auto name_at = [&](std::size_t at) { return path + '/' + (message.data() + at); };
        const auto result = [&](int code) { send(in.unique, code == 0 ? 0 : errno); };
        switch (in.opcode) {
        case FUSE_INIT: {
            const auto asked = part<fuse_init_in>(message, start);
            fuse_init_out out{};
            out.major = FUSE_KERNEL_VERSION;
            out.minor = std::min<std::uint32_t>(asked.minor, 31);
            out.max_readahead = asked.max_readahead;
            out.max_background = out.congestion_threshold = 100;
            out.max_write = 65536;
            send(in.unique, 0, &out, sizeof(out));
            return;
        }
        case FUSE_LOOKUP:
            answer_entry(in.unique, name_at(start));
            return;
        case FUSE_SETATTR: {
            const auto asked = part<fuse_setattr_in>(message, start);
            if ((asked.valid & FATTR_SIZE) != 0) {
                static_cast<void>(!truncate(path.c_str(), static_cast<off_t>(asked.size)));
            }
            if ((asked.valid & FATTR_MODE) != 0) {
                chmod(path.c_str(), asked.mode & 07777);
            }
            [[fallthrough]];
        }
        case FUSE_GETATTR: {
            fuse_attr_out out{};
            const int error = attributes(path, in.nodeid, out.attr);
            send(in.unique, error, &out, error == 0 ? sizeof(out) : 0);
            return;
        }
        case FUSE_READLINK: {
            std::array<char, 4096> target;
            const auto size = readlink(path.c_str(), target.data(), target.size());
            send(in.unique, size < 0 ? errno : 0, target.data(),
                 static_cast<std::size_t>(std::max<ssize_t>(size, 0)));
            return;
        }
        case FUSE_MKDIR:
            if (mkdir(name_at(start + sizeof(fuse_mkdir_in)).c_str(), 0700) != 0) {
                result(-1);
                return;
            }
            answer_entry(in.unique, name_at(start + sizeof(fuse_mkdir_in)));
            return;
        case FUSE_CREATE: {
            const auto asked = part<fuse_create_in>(message, start);
            const auto file = name_at(start + sizeof(asked));
            const Fd created(open(file.c_str(),
                                  static_cast<int>(asked.flags & (O_EXCL | O_TRUNC)) | O_CREAT |
                                      O_RDWR | O_CLOEXEC,
                                  asked.mode & 07777));
            struct {
                fuse_entry_out entry;
                Opened open;
            } out{};
            const int error = created ? entry(file, out.entry) : errno;
            send(in.unique, error, &out, error == 0 ? sizeof(out) : 0);
            return;
        }
        case FUSE_OPEN:
        case FUSE_OPENDIR: {
            const Opened out{};
            send(in.unique, 0, &out, sizeof(out));
            return;
        }
        case FUSE_READ: {
            const auto asked = part<fuse_read_in>(message, start);
            const Fd file(open(path.c_str(), O_RDONLY | O_CLOEXEC));
            std::vector<char> data(asked.size);
            const auto size =
                pread(file.get(), data.data(), data.size(), static_cast<off_t>(asked.offset));
            send(in.unique, size < 0 ? errno : 0, data.data(),
                 static_cast<std::size_t>(std::max<ssize_t>(size, 0)));
            return;
        }
        case FUSE_WRITE: {
            const auto asked = part<fuse_write_in>(message, start);
            const Fd file(open(path.c_str(), O_WRONLY | O_CLOEXEC));
            const auto size = pwrite(file.get(), message.data() + start + sizeof(asked), asked.size,
                                     static_cast<off_t>(asked.offset));
            const fuse_write_out out{.size = static_cast<std::uint32_t>(size), .padding = 0};
            send(in.unique, size < 0 ? errno : 0, &out, size < 0 ? 0 : sizeof(out));
            return;
        }
        case FUSE_READDIR:
            list(in.unique, path, part<fuse_read_in>(message, start));
            return;
        case FUSE_UNLINK:
            result(unlink(name_at(start).c_str()));
            return;
        case FUSE_RMDIR:
            result(rmdir(name_at(start).c_str()));
            return;
        case FUSE_RENAME:
        case FUSE_RENAME2: {
            const auto names = start + (in.opcode == FUSE_RENAME ? sizeof(fuse_rename_in)
                                                                 : sizeof(fuse_rename2_in));
            const std::string old_name(message.data() + names);
            const auto folder = part<fuse_rename_in>(message, start).newdir;
            const auto target =
                paths_[folder] + '/' + (message.data() + names + old_name.size() + 1);
            const int code = rename((path + '/' + old_name).c_str(), target.c_str());
            if (code == 0) {
                // The file keeps its number, and the one it replaces loses it.
                std::ranges::replace(paths_, target, std::string("/nonexistent"));
                std::ranges::replace(paths_, path + '/' + old_name, target);
            }
            result(code);
            return;
        }
        case FUSE_RELEASE:
        case FUSE_RELEASEDIR:
        case FUSE_FLUSH:
        case FUSE_FSYNC:
            send(in.unique, 0);
            return;
        case FUSE_FORGET:
        case FUSE_BATCH_FORGET:
        case FUSE_INTERRUPT:
            return; // These want no answer.
        default:
            send(in.unique, ENOSYS);
        }
    }

    void list(std::uint64_t unique, const std::string &path, const fuse_read_in &asked) const {
        const std::unique_ptr<DIR, decltype([](DIR *dir) { closedir(dir); })> entries(
            opendir(path.c_str()));
        std::string out;
        std::uint64_t at = 0;
        while (const auto *found = entries ? readdir(entries.get()) : nullptr) {
            const std::string name = found->d_name;
            if (++at <= asked.offset) {
                continue;
            }
            fuse_dirent head{};
            head.ino = found->d_ino;
            head.off = at;
            head.namelen = static_cast<std::uint32_t>(name.size());
            head.type = found->d_type;
            const auto size = FUSE_DIRENT_ALIGN(FUSE_NAME_OFFSET + name.size());
            if (out.size() + size > asked.size) {
                break;
            }
            const auto begin = out.size();
            out.append(reinterpret_cast<const char *>(&head), FUSE_NAME_OFFSET);
            out += name;
            out.resize(begin + size);
        }
        send(unique, 0, out.data(), out.size());
    }

    int connection_;
    Fd stop_;
    std::atomic<bool> hanging_ = false;
    std::mutex mutex_;
    std::vector<Message> kept_;
    // Of the nodes, by number. The first one does not exist.
    std::vector<std::string> paths_;
    std::thread thread_;
};

} // namespace minnow::testing
