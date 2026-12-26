#include "wayland/cursor_image.hpp"

#include "base/fd.hpp"

#include <algorithm>
#include <array>
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#include <string>
#include <sys/stat.h>

namespace minnow::wayland {
namespace {

struct Name {
    std::string_view css;
    // Older themes only have names from X11.
    std::array<std::string_view, 2> old = {};
};

// In the order of the enum.
constexpr std::array<Name, 35> names{{
    {"none"},
    {"default", {"left_ptr", "arrow"}},
    {"context-menu", {"left_ptr"}},
    {"help", {"question_arrow", "whats_this"}},
    {"pointer", {"hand2", "hand1"}},
    {"progress", {"left_ptr_watch", "half-busy"}},
    {"wait", {"watch"}},
    {"cell", {"plus"}},
    {"crosshair", {"cross", "tcross"}},
    {"text", {"xterm", "ibeam"}},
    {"vertical-text", {"xterm"}},
    {"alias", {"dnd-link", "link"}},
    {"copy", {"dnd-copy"}},
    {"move", {"dnd-move", "fleur"}},
    {"no-drop", {"dnd-none", "circle"}},
    {"not-allowed", {"crossed_circle", "forbidden"}},
    {"grab", {"openhand", "hand1"}},
    {"grabbing", {"closedhand", "fleur"}},
    {"e-resize", {"right_side"}},
    {"n-resize", {"top_side"}},
    {"ne-resize", {"top_right_corner"}},
    {"nw-resize", {"top_left_corner"}},
    {"s-resize", {"bottom_side"}},
    {"se-resize", {"bottom_right_corner"}},
    {"sw-resize", {"bottom_left_corner"}},
    {"w-resize", {"left_side"}},
    {"ew-resize", {"sb_h_double_arrow", "h_double_arrow"}},
    {"ns-resize", {"sb_v_double_arrow", "v_double_arrow"}},
    {"nesw-resize", {"fd_double_arrow", "size_bdiag"}},
    {"nwse-resize", {"bd_double_arrow", "size_fdiag"}},
    {"col-resize", {"sb_h_double_arrow", "split_h"}},
    {"row-resize", {"sb_v_double_arrow", "split_v"}},
    {"all-scroll", {"fleur", "size_all"}},
    {"zoom-in", {"zoom_in"}},
    {"zoom-out", {"zoom_out"}},
}};

constexpr std::size_t file_limit = std::size_t{16} << 20;
constexpr int picture_limit = 512; // pixels on a side
constexpr std::size_t theme_limit = 16;

std::string variable(const char *name, std::string_view otherwise) {
    const char *value = std::getenv(name);
    return std::string(value != nullptr && *value != '\0' ? value : otherwise);
}

std::vector<std::uint8_t> read_file(const std::string &path) {
    std::vector<std::uint8_t> data;
    const Fd fd(open(path.c_str(), O_RDONLY | O_CLOEXEC | O_NONBLOCK));
    struct stat info{};
    if (!fd || fstat(fd.get(), &info) != 0 || !S_ISREG(info.st_mode) || info.st_size <= 0 ||
        static_cast<std::size_t>(info.st_size) > file_limit) {
        return data;
    }
    data.resize(static_cast<std::size_t>(info.st_size));
    std::size_t done = 0;
    while (done < data.size()) {
        const auto count = read(fd.get(), data.data() + done, data.size() - done);
        if (count <= 0) {
            break;
        }
        done += static_cast<std::size_t>(count);
    }
    data.resize(done);
    return data;
}

std::vector<std::string> split(std::string_view text, std::string_view separators) {
    std::vector<std::string> parts;
    while (!text.empty()) {
        const auto end = std::min(text.find_first_of(separators), text.size());
        if (end > 0) {
            parts.emplace_back(text.substr(0, end));
        }
        text.remove_prefix(std::min(end + 1, text.size()));
    }
    return parts;
}

// The themes named after "Inherits =" in an index.theme file.
std::vector<std::string> parents(const std::string &index) {
    const auto file = read_file(index);
    const std::string_view text(reinterpret_cast<const char *>(file.data()), file.size());
    for (const auto &line : split(text, "\r\n")) {
        const auto equals = line.find('=');
        if (line.starts_with("Inherits") && equals != std::string::npos) {
            return split(std::string_view(line).substr(equals + 1), " \t,;:");
        }
    }
    return {};
}

} // namespace

std::string_view cursor_name(Cursor cursor) noexcept {
    return names[std::min(static_cast<std::size_t>(cursor), names.size() - 1)].css;
}

std::optional<CursorImage> read_cursor(std::span<const std::uint8_t> file, int size) {
    // Little-endian numbers. Reading past the end gives 0, which nothing accepts.
    const auto number = [file](std::size_t offset) -> std::uint32_t {
        if (offset > file.size() || file.size() - offset < 4) {
            return 0;
        }
        return file[offset] | std::uint32_t{file[offset + 1]} << 8 |
               std::uint32_t{file[offset + 2]} << 16 | std::uint32_t{file[offset + 3]} << 24;
    };
    constexpr std::uint32_t magic = 0x72756358; // "Xcur"
    constexpr std::uint32_t picture = 0xfffd0002;
    if (number(0) != magic) {
        return std::nullopt;
    }
    // A table of contents: type, size and place of each part.
    const std::size_t table = number(4);
    const std::size_t entries = std::min<std::size_t>(number(12), file.size() / 12);
    std::size_t best = 0;
    std::int64_t least = 0;
    for (std::size_t i = 0; i < entries; ++i) {
        const auto entry = table + i * 12;
        if (number(entry) != picture) {
            continue;
        }
        const auto distance = std::abs(std::int64_t{number(entry + 4)} - size);
        if (best == 0 || distance < least) {
            best = number(entry + 8);
            least = distance;
        }
    }
    if (best == 0 || number(best + 4) != picture) {
        return std::nullopt;
    }
    const auto width = number(best + 16), height = number(best + 20);
    const auto hot_x = number(best + 24), hot_y = number(best + 28);
    const std::size_t start = best + number(best);
    const std::size_t count = std::size_t{width} * height;
    if (width == 0 || height == 0 || width > picture_limit || height > picture_limit ||
        hot_x > width || hot_y > height || start > file.size() ||
        (file.size() - start) / 4 < count) {
        return std::nullopt;
    }
    CursorImage image{.size = {static_cast<int>(width), static_cast<int>(height)},
                      .hot_x = static_cast<int>(hot_x),
                      .hot_y = static_cast<int>(hot_y),
                      .pixels = std::vector<std::uint32_t>(count)};
    for (std::size_t i = 0; i < count; ++i) {
        image.pixels[i] = number(start + i * 4);
    }
    return image;
}

std::optional<CursorImage> find_cursor(Cursor cursor, int scale) {
    const int size = std::clamp(std::atoi(variable("XCURSOR_SIZE", "24").c_str()), 8, 256);
    const auto home = variable("HOME", "/");
    const auto data = variable("XDG_DATA_HOME", home + "/.local/share");
    const auto folders =
        split(variable("XCURSOR_PATH",
                       data + "/icons:" + home + "/.icons:/usr/share/icons:/usr/share/pixmaps"),
              ":");
    const auto &name = names[std::min(static_cast<std::size_t>(cursor), names.size() - 1)];
    std::vector<std::string> themes{variable("XCURSOR_THEME", "default")};
    std::vector<std::string> last_resorts{"Adwaita", "default"};
    // The list grows by the themes that each one is based on.
    for (std::size_t i = 0;; ++i) {
        while (i == themes.size()) {
            if (last_resorts.empty()) {
                return std::nullopt;
            }
            if (!std::ranges::contains(themes, last_resorts.back())) {
                themes.push_back(last_resorts.back());
            }
            last_resorts.pop_back();
        }
        for (const auto &folder : folders) {
            const auto theme = folder + "/" + themes[i];
            for (const auto file : {name.css, name.old[0], name.old[1]}) {
                if (file.empty()) {
                    continue;
                }
                const auto data = read_file(theme + "/cursors/" + std::string(file));
                if (auto image = read_cursor(data, size * scale)) {
                    return image;
                }
            }
            for (auto &parent : parents(theme + "/index.theme")) {
                if (themes.size() < theme_limit && !std::ranges::contains(themes, parent)) {
                    themes.push_back(std::move(parent));
                }
            }
        }
    }
}

} // namespace minnow::wayland
