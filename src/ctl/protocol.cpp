#include "ctl/protocol.hpp"

#include <algorithm>
#include <cstdlib>
#include <sys/un.h>

namespace minnow::ctl {
namespace {

std::string take(char *text, std::size_t length) {
    std::string result(text ? text : "", text ? length : 0);
    std::free(text);
    return result;
}

} // namespace

Result<std::string> socket_path() {
    const char *runtime = std::getenv("XDG_RUNTIME_DIR");
    if (!runtime || *runtime != '/') {
        return failure("XDG_RUNTIME_DIR is not set");
    }
    const char *display = std::getenv("WAYLAND_DISPLAY");
    std::string name = display && *display != '\0' ? display : "wayland-0";
    std::ranges::replace(name, '/', '-'); // it may be a whole path
    std::string path = std::string(runtime) + "/minnow/" + name + ".sock";
    if (path.size() >= sizeof(sockaddr_un::sun_path)) {
        return failure("The path " + path + " is too long for a socket");
    }
    return path;
}

Document parse(std::string_view text) noexcept {
    return Document(yyjson_read(text.data(), text.size(), YYJSON_READ_NOFLAG));
}

std::string_view text_of(yyjson_val *value) noexcept {
    return yyjson_is_str(value) ? std::string_view(yyjson_get_str(value), yyjson_get_len(value))
                                : std::string_view();
}

std::string to_text(const yyjson_mut_doc *doc) {
    std::size_t length = 0;
    // Together, these turn broken UTF-8 into U+FFFD.
    char *text = yyjson_mut_write(
        doc, YYJSON_WRITE_ALLOW_INVALID_UNICODE | YYJSON_WRITE_ESCAPE_UNICODE, &length);
    return take(text, length);
}

std::string to_pretty_text(yyjson_val *value) {
    std::size_t length = 0;
    char *text = yyjson_val_write(value, YYJSON_WRITE_PRETTY_TWO_SPACES, &length);
    return take(text, length);
}

} // namespace minnow::ctl
