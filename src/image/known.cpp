#include "image/known.hpp"

#include "base/fd.hpp"

#include <cerrno>
#include <fcntl.h>
#include <linux/openat2.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <unistd.h>

namespace minnow::image {

Known look_up(const std::string &path) {
    open_how how{};
    how.flags = O_PATH | O_CLOEXEC;
    how.resolve = RESOLVE_CACHED;
    const Fd file(
        static_cast<int>(syscall(SYS_openat2, AT_FDCWD, path.c_str(), &how, sizeof(how))));
    if (!file) {
        return {.state = errno == ENOENT || errno == ENOTDIR ? Known::State::nothing
                                                             : Known::State::unsure};
    }
    struct statx info;
    if (statx(file.get(), "", AT_EMPTY_PATH | AT_STATX_DONT_SYNC,
              STATX_MTIME | STATX_SIZE | STATX_INO | STATX_MNT_ID, &info) != 0) {
        return {};
    }
    return {.state = Known::State::file,
            .stamp = {.seconds = info.stx_mtime.tv_sec,
                      .size = info.stx_size,
                      .inode = info.stx_ino,
                      .nanoseconds = info.stx_mtime.tv_nsec},
            .mount = static_cast<std::uint32_t>(info.stx_mnt_id)};
}

} // namespace minnow::image
