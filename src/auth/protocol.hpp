#pragma once

#include <cstddef>
#include <cstdint>

// What minnow-lock and minnow-auth say to each other, over two pipes that nobody
// else has.
//
// minnow-auth writes messages: a Kind, the length of the text, and the text. It
// waits for an answer after a question. An answer is a length and that many
// bytes. Lengths are two bytes, the lower one first.
namespace minnow::auth {

inline constexpr int answers_fd = 0;
inline constexpr int messages_fd = 3;

enum class Kind : char {
    ask_hidden = 'h',  // a question, usually for the password
    ask_visible = 'v', // a question whose answer may be seen, such as a code
    info = 'i',
    error = 'e',
    // The last message is one of these. Accepted only counts if minnow-auth then
    // ends with exit code 0.
    accepted = 'y',
    refused = 'n',
    failed = 'f', // nothing was checked. The text says why.
};

inline constexpr std::size_t header_size = 3;
inline constexpr std::size_t text_limit = 512;
// PAM modules refuse longer ones.
inline constexpr std::size_t answer_limit = 511;

} // namespace minnow::auth
