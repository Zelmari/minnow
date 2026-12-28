#include "image/known.hpp"

#include "base/remembered.hpp"

#include <cerrno>
#include <fcntl.h>
#include <sys/stat.h>

namespace minnow::image {

Known look_up(const std::string &path) {
    const Fd file = open_remembered(path.c_str());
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
