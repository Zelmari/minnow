#include "base/remembered.hpp"

#include <algorithm>
#include <array>
#include <cerrno>
#include <cstddef>
#include <fcntl.h>
#include <linux/openat2.h>
#include <string_view>
#include <sys/syscall.h>
#include <unistd.h>

namespace minnow {
namespace {

Fd open_if_remembered(const char *path, unsigned flags) {
    open_how how{};
    how.flags = O_PATH | O_CLOEXEC | flags;
    how.resolve = RESOLVE_CACHED;
    return Fd(static_cast<int>(syscall(SYS_openat2, AT_FDCWD, path, &how, sizeof(how))));
}

} // namespace

Fd try_remembered(std::size_t names, const std::function<Fd()> &open) {
    // A walk to the root shows whether somebody mounts something now. It has to take at
    // least as long as the other one, or it often succeeds where that one fails. This many
    // successes in a row are no accident.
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
    const char *const root = &detour[(most_names - std::min(names, most_names)) * dots * 2];
    for (int attempt = 0, calm = 0; attempt < most_attempts && calm < enough; ++attempt) {
        Fd file = open();
        if (file || errno != EAGAIN) {
            return file;
        }
        calm = open_if_remembered(root, 0) ? calm + 1 : 0;
    }
    errno = EAGAIN;
    return {};
}

Fd open_remembered(const char *path, bool follow) {
    const auto names = std::ranges::count(std::string_view(path), '/') + 1;
    return try_remembered(static_cast<std::size_t>(names), [&] {
        return open_if_remembered(path, follow ? 0U : static_cast<unsigned>(O_NOFOLLOW));
    });
}

} // namespace minnow
