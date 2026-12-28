#include "base/session.hpp"

#include <algorithm>
#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <unistd.h>
#include <utility>

namespace minnow {
namespace {

// A socket at which nobody ever accepts. The kernel connects others as long as it
// listens, and hangs up when its last owner is gone, however that happened.
Fd open_socket() {
    return Fd(socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC | SOCK_NONBLOCK, 0));
}

template <typename Use> bool with_address(const std::string &path, Use use) {
    sockaddr_un place{};
    place.sun_family = AF_UNIX;
    if (path.size() >= sizeof(place.sun_path)) {
        return false;
    }
    path.copy(place.sun_path, path.size());
    return use(reinterpret_cast<const sockaddr *>(&place), socklen_t{sizeof(place)}) == 0;
}

} // namespace

Result<std::string> display_file(std::string_view suffix) {
    const char *runtime = std::getenv("XDG_RUNTIME_DIR");
    if (!runtime || *runtime != '/') {
        return failure("XDG_RUNTIME_DIR is not set");
    }
    const char *display = std::getenv("WAYLAND_DISPLAY");
    std::string name = display && *display != '\0' ? display : "wayland-0";
    std::ranges::replace(name, '/', '-'); // it may be a whole path
    std::string path = std::string(runtime) + "/minnow/" + name + std::string(suffix);
    if (path.size() >= sizeof(sockaddr_un::sun_path)) {
        return failure("The path " + path + " is too long for a socket");
    }
    return path;
}

Result<std::string> lock_file() {
    return display_file(".lock");
}

Fd announce_lock() {
    const auto path = lock_file();
    if (!path) {
        return {};
    }
    mkdir(path->substr(0, path->rfind('/')).c_str(), 0700);
    // Others look when the file gets its name, so it has to work by then.
    const auto draft = path->substr(0, path->rfind('/')) + "/." + std::to_string(getpid());
    unlink(draft.c_str());
    Fd fd = open_socket();
    const bool works =
        fd &&
        with_address(draft, [&](const auto *place,
                                socklen_t size) { return bind(fd.get(), place, size); }) &&
        listen(fd.get(), SOMAXCONN) == 0 && std::rename(draft.c_str(), path->c_str()) == 0;
    if (!works) {
        unlink(draft.c_str());
        fd.reset();
    }
    return fd;
}

FoundLock find_lock() {
    const auto path = lock_file();
    Fd fd = path ? open_socket() : Fd();
    errno = 0;
    const bool found = fd && with_address(*path, [&](const auto *place, socklen_t size) {
                           return connect(fd.get(), place, size);
                       });
    if (found) {
        return {.locked = true, .end = std::move(fd)};
    }
    // Its queue is full, but only one that still listens has a queue.
    return {.locked = fd && errno == EAGAIN};
}

} // namespace minnow
