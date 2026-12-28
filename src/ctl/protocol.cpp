#include "ctl/protocol.hpp"

#include "base/session.hpp"

#include <cstdlib>

namespace minnow::ctl {
namespace {

std::string take(char *text, std::size_t length) {
    std::string result(text ? text : "", text ? length : 0);
    std::free(text);
    return result;
}

} // namespace

Result<std::string> socket_path() {
    return display_file(".sock");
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
