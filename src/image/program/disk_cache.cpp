#include "image/program/disk_cache.hpp"

#include "base/remembered.hpp"

#include <algorithm>
#include <array>
#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <dirent.h>
#include <fcntl.h>
#include <functional>
#include <linux/openat2.h>
#include <memory>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <sys/uio.h>
#include <unistd.h>
#include <vector>

namespace minnow::image {
namespace {

// At the start of each file. The key and the pixels follow.
struct Header {
    // Change it whenever the format or the drawing changes.
    static constexpr std::uint64_t current = 0x6d696e6e6f770002;
    std::uint64_t version = current;
    // Of everything else in the file. A crash of the computer can leave a file that
    // has the right size and the wrong content.
    std::uint64_t checksum = 0;
    std::int32_t width = 0, height = 0;
    std::int32_t natural_width = 0, natural_height = 0;
    std::uint32_t key_size = 0;
    std::uint32_t flags = 0;
};

// So that no byte of it is left to chance.
static_assert(sizeof(Header) == 40);

std::string_view text(std::span<const std::byte> bytes) {
    return {reinterpret_cast<const char *>(bytes.data()), bytes.size()};
}

std::uint64_t checksum(Header header, std::string_view key, const Pixels &pixels) {
    header.checksum = 0;
    const std::hash<std::string_view> hash;
    return (hash(text(std::as_bytes(std::span(&header, 1)))) * 31 + hash(key)) * 31 +
           hash(text(pixels.as_bytes()));
}

using Name = std::array<char, 40>;

Name file_name(std::string_view key) {
    Name name{};
    std::snprintf(name.data(), name.size(), "%016zx", std::hash<std::string_view>{}(key));
    return name;
}

bool make_folders(std::string path) {
    for (std::size_t end = path.find('/', 1);; end = path.find('/', end + 1)) {
        const bool last = end == std::string::npos;
        if (!last) {
            path[end] = '\0';
        }
        if (mkdir(path.c_str(), 0700) != 0 && errno != EEXIST) {
            return false;
        }
        if (last) {
            return true;
        }
        path[end] = '/';
    }
}

} // namespace

std::string DiskCache::default_folder() {
    for (const auto &[variable, rest] :
         {std::pair("XDG_CACHE_HOME", ""), std::pair("HOME", "/.cache")}) {
        if (const char *base = std::getenv(variable); base != nullptr && *base == '/') {
            return std::string(base) + rest + "/minnow/images";
        }
    }
    return {};
}

DiskCache::DiskCache(std::string folder, std::size_t limit)
    : folder_(std::move(folder)), limit_(limit) {
    if (!folder_.empty() && make_folders(folder_)) {
        directory_.reset(open(folder_.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC));
    }
}

std::optional<DiskCache::Picture> DiskCache::load(std::string_view key, bool wait) const {
    if (!directory_) {
        return {};
    }
    open_how how{};
    how.flags = O_RDONLY | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK;
    how.resolve = RESOLVE_CACHED;
    const auto name = file_name(key);
    const Fd file = wait ? Fd(openat(directory_.get(), name.data(), static_cast<int>(how.flags)))
                         : try_remembered(1, [&] {
                               return Fd(static_cast<int>(syscall(SYS_openat2, directory_.get(),
                                                                  name.data(), &how, sizeof(how))));
                           });
    const int flags = wait ? 0 : RWF_NOWAIT;
    Header header;
    const iovec start{.iov_base = &header, .iov_len = sizeof(header)};
    struct stat info;
    if (!file || fstat(file.get(), &info) != 0 ||
        preadv2(file.get(), &start, 1, 0, flags) != sizeof(header) ||
        header.version != Header::current || !size_allowed(header.width, header.height) ||
        header.key_size != key.size()) {
        return {};
    }
    auto pixels = Pixels::create(header.width, header.height);
    std::string stored(key.size(), '\0');
    if (!pixels || static_cast<std::size_t>(info.st_size) !=
                       sizeof(header) + stored.size() + pixels->bytes()) {
        return {};
    }
    const std::array<iovec, 2> parts{{{.iov_base = stored.data(), .iov_len = stored.size()},
                                      {.iov_base = pixels->data(), .iov_len = pixels->bytes()}}};
    if (preadv2(file.get(), parts.data(), parts.size(), sizeof(header), flags) !=
            static_cast<ssize_t>(stored.size() + pixels->bytes()) ||
        stored != key || checksum(header, key, *pixels) != header.checksum) {
        return {};
    }
    return Picture{.pixels = std::move(*pixels),
                   .natural_width = header.natural_width,
                   .natural_height = header.natural_height,
                   .flags = static_cast<std::uint8_t>(header.flags)};
}

void DiskCache::store(std::string_view key, const Picture &picture) {
    if (!directory_) {
        return;
    }
    Name temporary{};
    std::snprintf(temporary.data(), temporary.size(), "new-%d-%u", getpid(), ++stored_);
    const Fd file(
        openat(directory_.get(), temporary.data(), O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0600));
    if (!file) {
        return;
    }
    Header header{.width = picture.pixels.width(),
                  .height = picture.pixels.height(),
                  .natural_width = picture.natural_width,
                  .natural_height = picture.natural_height,
                  .key_size = static_cast<std::uint32_t>(key.size()),
                  .flags = picture.flags};
    header.checksum = checksum(header, key, picture.pixels);
    const auto part = [](const void *data, std::size_t size) {
        return iovec{.iov_base = const_cast<void *>(data), .iov_len = size};
    };
    const std::array parts{part(&header, sizeof(header)), part(key.data(), key.size()),
                           part(picture.pixels.data(), picture.pixels.bytes())};
    const auto size = static_cast<ssize_t>(sizeof(header) + key.size() + picture.pixels.bytes());
    if (writev(file.get(), parts.data(), parts.size()) != size ||
        renameat(directory_.get(), temporary.data(), directory_.get(), file_name(key).data()) !=
            0) {
        unlinkat(directory_.get(), temporary.data(), 0);
    }
}

void DiskCache::clean() {
    if (!directory_ || stored_ == 0) {
        return;
    }
    // Of its own, because reading a folder moves the position in it.
    Fd fd(openat(directory_.get(), ".", O_RDONLY | O_DIRECTORY | O_CLOEXEC));
    const std::unique_ptr<DIR, int (*)(DIR *)> folder(fd ? fdopendir(fd.get()) : nullptr, closedir);
    if (!folder) {
        return;
    }
    fd.release();
    struct Item {
        std::int64_t used;
        std::size_t bytes;
        std::string name;
    };
    std::vector<Item> items;
    std::size_t total = 0;
    while (const auto *entry = readdir(folder.get())) {
        struct stat info;
        if (fstatat(directory_.get(), entry->d_name, &info, AT_SYMLINK_NOFOLLOW) != 0 ||
            !S_ISREG(info.st_mode)) {
            continue;
        }
        const auto bytes = static_cast<std::size_t>(info.st_blocks) * 512;
        total += bytes;
        // Reading a file updates its time at most once a day, which is enough here.
        items.push_back({.used = std::max(info.st_atim.tv_sec, info.st_mtim.tv_sec),
                         .bytes = bytes,
                         .name = entry->d_name});
    }
    if (total <= limit_) {
        return;
    }
    std::ranges::sort(items, {}, &Item::used);
    for (const auto &item : items) {
        // Some room, so that the next icon does not start this again.
        if (total <= limit_ / 4 * 3) {
            return;
        }
        if (unlinkat(directory_.get(), item.name.c_str(), 0) == 0) {
            total -= item.bytes;
        }
    }
}

} // namespace minnow::image
