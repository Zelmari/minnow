#pragma once

#include "base/fd.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <cerrno>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <linux/fuse.h>
#include <map>
#include <mutex>
#include <poll.h>
#include <set>
#include <string>
#include <sys/eventfd.h>
#include <sys/stat.h>
#include <sys/uio.h>
#include <thread>
#include <unistd.h>
#include <vector>

namespace minnow::image {

// Answers for a FUSE file system with one folder of files, and can keep others
// waiting. Whoever waits cannot be stopped, not even with SIGKILL, until there is
// an answer or the connection is closed.
class SlowDrive {
  public:
    enum class Mode : std::uint8_t {
        answer,
        // Everything but the content of files.
        keep_content,
        // Files can only be read once.
        keep_second_look,
        // Nothing gets an answer.
        dead,
    };

    // The connection has to stay open for as long as this exists.
    SlowDrive(int connection, std::map<std::string, std::string> files, Mode mode)
        : connection_(connection), stop_(eventfd(0, EFD_CLOEXEC)), mode_(mode) {
        for (auto &[name, content] : files) {
            files_.push_back({.name = name, .content = std::move(content)});
        }
        thread_ = std::thread([this] { run(); });
    }
    ~SlowDrive() {
        wake();
        thread_.join();
    }
    SlowDrive(const SlowDrive &) = delete;
    SlowDrive &operator=(const SlowDrive &) = delete;

    // Everybody who waits gets an answer now.
    void answer_all() {
        mode_ = Mode::answer;
        const std::lock_guard lock(mutex_);
        for (const auto &request : std::exchange(kept_, {})) {
            answer(request);
        }
    }
    // Nobody notices if the size stays the same.
    void replace(const std::string &name, std::string content) {
        const std::lock_guard lock(mutex_);
        std::ranges::find(files_, name, &File::name)->content = std::move(content);
    }
    // How many files somebody waits for the content of.
    std::size_t files_waited_for() {
        const std::lock_guard lock(mutex_);
        std::set<std::uint64_t> nodes;
        for (const auto &request : kept_) {
            if (header(request).opcode == FUSE_READ) {
                nodes.insert(header(request).nodeid);
            }
        }
        return nodes.size();
    }
    std::size_t requests_waiting() {
        const std::lock_guard lock(mutex_);
        return kept_.size();
    }

  private:
    using Message = std::vector<char>;
    struct File {
        std::string name, content;
        bool seen = false; // to its end
    };

    static fuse_in_header header(const Message &message) {
        fuse_in_header header;
        std::memcpy(&header, message.data(), sizeof(header));
        return header;
    }
    template <typename Body> static Body body(const Message &message) {
        Body body{};
        std::memcpy(&body, message.data() + sizeof(fuse_in_header),
                    std::min(sizeof(body), message.size() - sizeof(fuse_in_header)));
        return body;
    }

    void wake() const {
        const std::uint64_t one = 1;
        static_cast<void>(write(stop_.get(), &one, sizeof(one)));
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
            const auto opcode = header(message).opcode;
            const std::lock_guard lock(mutex_);
            const bool keep = mode_ == Mode::dead ? opcode != FUSE_INIT
                                                  : opcode == FUSE_READ && keeps_content(message);
            if (keep) {
                kept_.push_back(std::move(message));
            } else {
                answer(message);
            }
        }
    }

    bool keeps_content(const Message &message) {
        if (mode_ != Mode::keep_second_look) {
            return mode_ == Mode::keep_content;
        }
        auto &file = files_[header(message).nodeid - 2];
        const bool seen = file.seen;
        file.seen = seen || body<fuse_read_in>(message).offset >= file.content.size();
        return seen;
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

    fuse_attr attributes(std::uint64_t node) const {
        fuse_attr result{};
        result.ino = node;
        result.nlink = 1;
        result.mode = node == FUSE_ROOT_ID ? S_IFDIR | 0700 : S_IFREG | 0600;
        result.size = node == FUSE_ROOT_ID ? 0 : files_[node - 2].content.size();
        result.blksize = 4096;
        return result;
    }

    void answer(const Message &message) const {
        const auto in = header(message);
        switch (in.opcode) {
        case FUSE_INIT: {
            const auto asked = body<fuse_init_in>(message);
            fuse_init_out out{};
            out.major = FUSE_KERNEL_VERSION;
            out.minor = std::min<std::uint32_t>(asked.minor, 31);
            out.max_readahead = asked.max_readahead;
            out.max_background = out.congestion_threshold = 100;
            out.max_write = 4096;
            send(in.unique, 0, &out, sizeof(out));
            return;
        }
        case FUSE_LOOKUP: {
            const char *name = message.data() + sizeof(in);
            const auto file = std::ranges::find(files_, name, &File::name);
            if (file == files_.end()) {
                send(in.unique, ENOENT);
                return;
            }
            fuse_entry_out out{};
            out.nodeid = static_cast<std::uint64_t>(file - files_.begin()) + 2;
            out.attr = attributes(out.nodeid);
            send(in.unique, 0, &out, sizeof(out));
            return;
        }
        case FUSE_GETATTR: {
            fuse_attr_out out{};
            out.attr = attributes(in.nodeid);
            send(in.unique, 0, &out, sizeof(out));
            return;
        }
        case FUSE_OPEN: {
            // Later versions of the protocol have a longer one.
            std::array<char, 16> out{};
            // The kernel would remember what it has read.
            const std::uint32_t flags = mode_ == Mode::keep_second_look ? FOPEN_DIRECT_IO : 0;
            std::memcpy(out.data() + offsetof(fuse_open_out, open_flags), &flags, sizeof(flags));
            send(in.unique, 0, out.data(), out.size());
            return;
        }
        case FUSE_READ: {
            const auto asked = body<fuse_read_in>(message);
            const auto &content = files_[in.nodeid - 2].content;
            const auto start = std::min<std::size_t>(asked.offset, content.size());
            send(in.unique, 0, content.data() + start,
                 std::min<std::size_t>(asked.size, content.size() - start));
            return;
        }
        case FUSE_RELEASE:
        case FUSE_FLUSH:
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

    int connection_;
    Fd stop_;
    std::atomic<Mode> mode_;
    std::vector<File> files_;
    std::mutex mutex_;
    std::vector<Message> kept_;
    std::thread thread_;
};

} // namespace minnow::image
