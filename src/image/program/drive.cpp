#include "image/program/drive.hpp"

#include "base/fd.hpp"
#include "image/known.hpp"

#include <algorithm>
#include <array>
#include <cerrno>
#include <charconv>
#include <climits>
#include <fcntl.h>
#include <optional>
#include <string_view>
#include <unistd.h>
#include <utility>
#include <vector>

namespace minnow::image {
namespace {

// As many as the kernel follows.
constexpr int most_links = 40;

struct Mount {
    std::uint32_t id = 0;
    std::string path;
    bool local = false;
};

// Those that never wait for a server or another program.
constexpr std::array<std::string_view, 16> local_types{
    "bcachefs", "btrfs", "erofs",  "exfat",    "ext2",  "ext3", "ext4", "f2fs",
    "overlay",  "ramfs", "rootfs", "squashfs", "tmpfs", "vfat", "xfs",  "zfs"};

std::string_view next_word(std::string_view &line) {
    const auto word = line.substr(0, line.find(' '));
    line.remove_prefix(std::min(word.size() + 1, line.size()));
    return word;
}

// The kernel writes a space as \040.
std::string unescape(std::string_view text) {
    std::string result;
    while (!text.empty()) {
        unsigned value = 0;
        if (text.size() >= 4 && text[0] == '\\' &&
            std::from_chars(text.data() + 1, text.data() + 4, value, 8).ptr == text.data() + 4) {
            result += static_cast<char>(value);
            text.remove_prefix(4);
        } else {
            result += text[0];
            text.remove_prefix(1);
        }
    }
    return result;
}

std::vector<Mount> read_mounts() {
    const Fd file(open("/proc/self/mountinfo", O_RDONLY | O_CLOEXEC));
    std::string content;
    std::array<char, 4096> part;
    for (ssize_t size = 0; file && (size = read(file.get(), part.data(), part.size())) > 0;) {
        content.append(part.data(), static_cast<std::size_t>(size));
    }
    std::vector<Mount> mounts;
    for (std::string_view rest = content; !rest.empty();) {
        auto line = rest.substr(0, rest.find('\n'));
        rest.remove_prefix(std::min(line.size() + 1, rest.size()));
        // 36 35 98:0 /root /where/it/is ...
        Mount mount;
        const auto id = next_word(line);
        std::from_chars(id.data(), id.data() + id.size(), mount.id);
        for (int i = 0; i < 3; ++i) {
            next_word(line);
        }
        mount.path = unescape(next_word(line));
        if (mount.path == "/") {
            mount.path.clear();
        }
        // The options are followed by some more words, a dash and the type.
        const auto type = line.find(" - ");
        line.remove_prefix(std::min(type == std::string_view::npos ? type : type + 3, line.size()));
        mount.local = std::ranges::contains(local_types, next_word(line));
        mounts.push_back(std::move(mount));
    }
    return mounts;
}

// The path has no links in it.
const Mount *mount_of(std::string_view path, const std::vector<Mount> &mounts) {
    const Mount *best = nullptr;
    for (const auto &mount : mounts) {
        const bool inside = path.starts_with(mount.path) &&
                            (path.size() == mount.path.size() || path[mount.path.size()] == '/');
        // The last one of the same length hides the others.
        if (inside && (best == nullptr || mount.path.size() >= best->path.size())) {
            best = &mount;
        }
    }
    return best;
}

// Calls `enter` with each mount on the way, or null if there is none.
bool follow(const std::string &path, const std::vector<Mount> &mounts,
            const std::function<bool(const Mount *)> &enter) {
    std::optional<const Mount *> drive;
    std::string done;
    std::string rest = path;
    for (int links = 0; !rest.empty();) {
        const auto name = rest.substr(0, rest.find('/'));
        rest.erase(0, name.size() + 1);
        if (name.empty() || name == ".") {
            continue;
        }
        if (name == "..") {
            done.erase(std::min(done.rfind('/'), done.size()));
            continue;
        }
        const auto next = done + '/' + name;
        const auto next_drive = mount_of(next, mounts);
        if (drive != next_drive) {
            drive = next_drive;
            if (!enter(next_drive)) {
                return false;
            }
        }
        std::array<char, PATH_MAX> target;
        const auto size = readlink(next.c_str(), target.data(), target.size());
        if (size < 0 && errno == EINVAL) {
            done = next;
            continue;
        }
        if (size <= 0 || ++links > most_links) {
            // Opening it will fail as well.
            return true;
        }
        if (target[0] == '/') {
            done.clear();
        }
        rest = std::string(target.data(), static_cast<std::size_t>(size)) + '/' + rest;
    }
    return true;
}

} // namespace

bool approach(const std::string &path, const std::function<bool(std::uint32_t drive)> &enter) {
    if (const auto known = look_up(path); known.state == Known::State::file) {
        return enter(known.mount);
    }
    return follow(path, read_mounts(),
                  [&enter](const Mount *mount) { return enter(mount != nullptr ? mount->id : 0); });
}

std::vector<std::string> not_on_local_disks(std::vector<std::string> paths) {
    const auto mounts = read_mounts();
    std::erase_if(paths, [&mounts](const std::string &path) {
        return follow(path, mounts,
                      [](const Mount *mount) { return mount != nullptr && mount->local; });
    });
    return paths;
}

} // namespace minnow::image
