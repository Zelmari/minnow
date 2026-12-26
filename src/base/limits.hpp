#pragma once

#include <cstddef>

// The most Minnow accepts from other programs. Longer text is cut, larger data refused.
namespace minnow::limits {

inline constexpr std::size_t window_title = 1024;
inline constexpr std::size_t app_id = 256;
inline constexpr std::size_t name = 256;
inline constexpr std::size_t notification_title = 256;
inline constexpr std::size_t notification_body = 4096;
inline constexpr std::size_t image_side = 8192;
inline constexpr std::size_t image_bytes = std::size_t{64} << 20;
// Any other text or list from a service on the D-Bus.
inline constexpr std::size_t text = 4096;
inline constexpr std::size_t list = 512;
inline constexpr std::size_t image_file = std::size_t{64} << 20;
// Of all pictures in use at the same time.
inline constexpr std::size_t image_total = std::size_t{256} << 20;
// Rows of a list that exist at the same time, however small they are.
inline constexpr std::size_t list_rows = 1000;
inline constexpr std::size_t message = std::size_t{1} << 20;
// Sway describes all windows in one message, with about 1.5 KiB for each.
inline constexpr std::size_t compositor_message = std::size_t{8} << 20;
inline constexpr std::size_t clipboard = std::size_t{4} << 20;
// A picture on the clipboard, as the file it is.
inline constexpr std::size_t clipboard_picture = std::size_t{16} << 20;
// Everything that the history of the clipboard keeps.
inline constexpr std::size_t clipboard_history = std::size_t{32} << 20;
inline constexpr std::size_t command_output = std::size_t{4} << 20;
inline constexpr std::size_t command_line = std::size_t{64} << 10;
inline constexpr std::size_t file = std::size_t{16} << 20;
inline constexpr std::size_t settings = std::size_t{1} << 20;

} // namespace minnow::limits
