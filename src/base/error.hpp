#pragma once

#include <cstring>
#include <expected>
#include <string>
#include <utility>

namespace minnow {

// A failure, in words a user can act on: "Could not open /etc/x: Permission denied".
struct Error {
    std::string message;
    // An errno value, or 0 if there is none.
    int code = 0;
};

template <typename T> using Result = std::expected<T, Error>;

inline std::unexpected<Error> failure(std::string message, int code = 0) {
    return std::unexpected(Error{std::move(message), code});
}

// "What failed: Permission denied".
inline std::unexpected<Error> system_failure(std::string what, int code) {
    return std::unexpected(Error{std::move(what) + ": " + std::strerror(code), code});
}

} // namespace minnow
