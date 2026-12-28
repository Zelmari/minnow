#pragma once

#include "image/fit.hpp"

#include <cstddef>
#include <cstdint>

// What the shell and minnow-image say to each other over a SOCK_SEQPACKET
// socket. The shell sends one Request for each picture, followed by its texts.
// The helper answers each with one Reply, in any order, followed by the error
// text if there is one. Before that, it may say that the picture waits. The pixels come as a sealed
// memory file next to it. A file that only exists in the shell's memory goes to the helper the same
// way. The helper exits when the shell closes the socket.
namespace minnow::image::wire {

// Change it whenever something below changes. An update can replace the helper
// while an older shell is running.
inline constexpr std::uint32_t version = 0x6d6e6904;

inline constexpr std::size_t path_limit = 4096;
inline constexpr std::size_t message_limit = 256;

struct Request {
    static constexpr std::uint8_t with_color = 1;
    static constexpr std::uint8_t generic_names = 2;
    // The file comes with the request, which has no source then.
    static constexpr std::uint8_t attached = 4;
    // After the texts comes the Stamp of the file as the shell knows it. If the
    // file still has it, the answer is `unchanged`.
    static constexpr std::uint8_t known = 8;

    std::uint32_t version = wire::version;
    std::uint32_t id = 0;
    std::int32_t width = 0, height = 0; // as on screen, before the scale
    float scale = 1;
    std::uint32_t color = 0; // 0xrrggbb
    Fit fit = Fit::icon;
    std::uint8_t flags = 0;
    // These texts follow, without anything in between.
    std::uint16_t source_size = 0, theme_size = 0, folder_size = 0;
};

// Tells one version of a file from the next.
struct Stamp {
    std::int64_t seconds = 0;
    std::uint64_t size = 0, inode = 0;
    std::uint32_t nanoseconds = 0;
    std::uint32_t unused = 0;
    bool operator==(const Stamp &) const = default;
};

inline constexpr std::size_t request_limit = sizeof(Request) + 3 * path_limit + sizeof(Stamp);

enum class Status : std::uint8_t {
    ready,
    missing,
    failed,
    unchanged,
    // Not the answer yet. Its drive takes long or it needs much work, so the shell
    // should not wait for this one before it sends others.
    waiting,
    // For no picture, so the id is 0. Some processes of the helper wait for a drive
    // and cannot be stopped. It wants to run on, so that it does not lose count of
    // them, until it says `leave`.
    stay,
    leave,
};

struct Reply {
    static constexpr std::uint8_t symbolic = 1;
    // A different color gives different pixels.
    static constexpr std::uint8_t follows_color = 2;

    std::uint32_t version = wire::version;
    std::uint32_t id = 0;
    std::int32_t width = 0, height = 0;                 // of the pixels
    std::int32_t natural_width = 0, natural_height = 0; // of the file
    Stamp stamp = {};                                   // of the file, if it could be opened
    Status status = Status::failed;
    std::uint8_t flags = 0;
};

inline constexpr std::size_t reply_limit = sizeof(Reply) + message_limit;

} // namespace minnow::image::wire
