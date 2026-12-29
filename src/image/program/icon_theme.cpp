#include "image/program/icon_theme.hpp"

#include "base/fd.hpp"
#include "base/limits.hpp"
#include "image/fit.hpp"

#include <algorithm>
#include <array>
#include <charconv>
#include <cmath>
#include <cstdlib>
#include <dirent.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#include <utility>

namespace minnow::image {
namespace {

// Real themes stay far below these.
constexpr std::size_t index_limit = std::size_t{1} << 20;
constexpr std::size_t folder_limit = 4096;
constexpr std::size_t chain_limit = 32;
constexpr int size_limit = 4096;

std::string_view trim(std::string_view text) {
    constexpr std::string_view space = " \t\r";
    const auto first = text.find_first_not_of(space);
    if (first == std::string_view::npos) {
        return {};
    }
    return text.substr(first, text.find_last_not_of(space) - first + 1);
}

// Takes everything up to the separator off the front.
std::string_view next(std::string_view &rest, char separator) {
    const auto end = std::min(rest.find(separator), rest.size());
    const auto part = trim(rest.substr(0, end));
    rest.remove_prefix(std::min(end + 1, rest.size()));
    return part;
}

std::optional<std::string> read_file(const std::string &path) {
    const Fd file(open(path.c_str(), O_RDONLY | O_CLOEXEC | O_NONBLOCK));
    struct stat info;
    if (!file || fstat(file.get(), &info) != 0 || !S_ISREG(info.st_mode) || info.st_size <= 0 ||
        static_cast<std::size_t>(info.st_size) > index_limit) {
        return {};
    }
    std::string text(static_cast<std::size_t>(info.st_size), '\0');
    const auto size = read(file.get(), text.data(), text.size());
    text.resize(static_cast<std::size_t>(std::max<ssize_t>(size, 0)));
    return text;
}

bool is_folder(const std::string &path) {
    struct stat info;
    return stat(path.c_str(), &info) == 0 && S_ISDIR(info.st_mode);
}

// hicolor comes with hundreds of folders, and most of them stay empty.
bool has_files(const std::string &path) {
    const Fd folder(open(path.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC));
    alignas(dirent64) std::array<char, 1024> buffer;
    for (;;) {
        const auto size = folder ? getdents64(folder.get(), buffer.data(), buffer.size()) : 0;
        if (size <= 0) {
            return false;
        }
        for (ssize_t at = 0; at < size;) {
            const auto *entry = reinterpret_cast<const dirent64 *>(buffer.data() + at);
            if (entry->d_name[0] != '.') {
                return true;
            }
            at += entry->d_reclen;
        }
    }
}

bool exists(const std::string &path) {
    return access(path.c_str(), R_OK) == 0;
}

// Whether a name is only a name, and cannot lead to another folder.
bool plain(std::string_view name) {
    return !name.empty() && name.size() <= limits::name && !name.contains('/') &&
           !name.contains('\0') && name != "." && name != "..";
}

std::vector<std::string_view> split_list(std::string_view text) {
    std::vector<std::string_view> parts;
    while (!text.empty() && parts.size() < folder_limit) {
        if (const auto part = next(text, ','); !part.empty()) {
            parts.push_back(part);
        }
    }
    return parts;
}

} // namespace

struct IconThemes::Folder {
    enum class Type : std::uint8_t { threshold, fixed, scalable };
    enum class Content : std::uint8_t { unknown, none, some };
    std::string path;
    int size = 0, scale = 1;
    int min = 0, max = 0;
    int threshold = 2;
    Type type = Type::threshold;
    Content content = Content::unknown;
};

struct IconThemes::Theme {
    std::string name;
    std::vector<Folder> folders;
    std::vector<std::string> parents;
    // For the size that was asked for last.
    int size = 0, pixels = 0, scale = 0;
    std::vector<Candidate> candidates;
};

IconThemes::IconThemes(std::vector<std::string> folders, std::vector<std::string> loose)
    : folders_(std::move(folders)), loose_(std::move(loose)) {}
IconThemes::~IconThemes() = default;
IconThemes::IconThemes(IconThemes &&) noexcept = default;
IconThemes &IconThemes::operator=(IconThemes &&) noexcept = default;

IconThemes IconThemes::from_environment() {
    const auto variable = [](const char *name) {
        const char *value = std::getenv(name);
        return std::string_view(value == nullptr ? "" : value);
    };
    std::vector<std::string> folders;
    std::vector<std::string> pixmaps;
    const std::string home(variable("HOME"));
    std::string data(variable("XDG_DATA_HOME"));
    if (!data.starts_with('/')) {
        data = home + "/.local/share";
    }
    if (home.starts_with('/')) {
        folders.push_back(home + "/.icons");
    }
    auto rest = variable("XDG_DATA_DIRS");
    if (rest.empty()) {
        rest = "/usr/local/share:/usr/share";
    }
    const auto add = [&](std::string_view folder) {
        if (folder.starts_with('/') && folders.size() < chain_limit) {
            folders.push_back(std::string(folder) + "/icons");
            pixmaps.push_back(std::string(folder) + "/pixmaps");
        }
    };
    add(data);
    while (!rest.empty()) {
        add(next(rest, ':'));
    }
    if (std::ranges::find(pixmaps, "/usr/share/pixmaps") == pixmaps.end()) {
        pixmaps.emplace_back("/usr/share/pixmaps");
    }
    return {std::move(folders), std::move(pixmaps)};
}

std::vector<std::string> IconThemes::places() const {
    auto all = folders_;
    all.append_range(loose_);
    return all;
}

void IconThemes::drop_missing() {
    if (!std::exchange(dropped_, true)) {
        for (auto *places : {&folders_, &loose_}) {
            std::erase_if(*places, [](const auto &path) { return !is_folder(path); });
        }
    }
}

IconThemes::Theme *IconThemes::theme(std::string_view name) {
    for (const auto &theme : themes_) {
        if (theme->name == name) {
            return theme->folders.empty() && theme->parents.empty() ? nullptr : theme.get();
        }
    }
    themes_.push_back(std::make_unique<Theme>());
    auto &theme = *themes_.back();
    theme.name = name;
    if (!plain(name)) {
        return nullptr;
    }
    // A theme may be spread over several folders. The first index counts.
    std::vector<std::string> places;
    std::optional<std::string> index;
    for (const auto &folder : folders_) {
        auto place = folder + "/" + theme.name;
        if (is_folder(place)) {
            if (!index) {
                index = read_file(place + "/index.theme");
            }
            places.push_back(std::move(place));
        }
    }
    if (!index) {
        return nullptr;
    }

    struct Section {
        std::string_view name;
        Folder folder;
    };
    std::vector<Section> sections;
    std::vector<std::string_view> listed;
    bool main = false;
    std::string_view rest = *index;
    while (!rest.empty()) {
        const auto line = next(rest, '\n');
        if (line.starts_with('[')) {
            const auto section = line.substr(1, line.find(']') - 1);
            main = section == "Icon Theme";
            if (!main && sections.size() < folder_limit) {
                sections.push_back({.name = section, .folder = {}});
            }
            continue;
        }
        auto value = line;
        const auto key = next(value, '=');
        value = trim(value);
        if (main) {
            if (key == "Directories" || key == "ScaledDirectories") {
                listed.append_range(split_list(value));
            } else if (key == "Inherits") {
                for (const auto parent : split_list(value)) {
                    theme.parents.emplace_back(parent);
                }
            }
            continue;
        }
        if (sections.empty()) {
            continue;
        }
        auto &folder = sections.back().folder;
        const auto number = [value](int &result) {
            int parsed = 0;
            if (std::from_chars(value.data(), value.data() + value.size(), parsed).ec ==
                std::errc()) {
                result = std::clamp(parsed, 1, size_limit);
            }
        };
        if (key == "Size") {
            number(folder.size);
        } else if (key == "Scale") {
            number(folder.scale);
        } else if (key == "MinSize") {
            number(folder.min);
        } else if (key == "MaxSize") {
            number(folder.max);
        } else if (key == "Threshold") {
            number(folder.threshold);
        } else if (key == "Type") {
            folder.type = value == "Fixed"      ? Folder::Type::fixed
                          : value == "Scalable" ? Folder::Type::scalable
                                                : Folder::Type::threshold;
        }
    }
    std::ranges::sort(listed);
    for (auto &[section, folder] : sections) {
        if (folder.size == 0 || section.contains("..") ||
            !std::ranges::binary_search(listed, section)) {
            continue;
        }
        folder.min = folder.min == 0 ? folder.size : folder.min;
        folder.max = folder.max == 0 ? folder.size : folder.max;
        for (const auto &place : places) {
            if (theme.folders.size() < folder_limit) {
                auto &added = theme.folders.emplace_back(folder);
                added.path = place + "/" + std::string(section);
            }
        }
    }
    return &theme;
}

std::optional<std::string> IconThemes::find_in(Theme &theme, std::string_view name, int size,
                                               int pixels, int scale) {
    if (theme.size != size || theme.pixels != pixels || theme.scale != scale) {
        theme.size = size;
        theme.pixels = pixels;
        theme.scale = scale;
        theme.candidates.clear();
        // From one group to the next, everything is worse.
        constexpr std::uint32_t group = 2 * size_limit * size_limit;
        for (std::size_t i = 0; i < theme.folders.size(); ++i) {
            const auto &folder = theme.folders[i];
            const auto off = static_cast<std::uint32_t>(std::abs(folder.size - size));
            const bool any_size =
                folder.type == Folder::Type::scalable && folder.min <= size && size <= folder.max;
            const bool exact = folder.scale == scale && (any_size || off == 0);
            const bool close = folder.scale == scale && folder.type == Folder::Type::threshold &&
                               off <= static_cast<std::uint32_t>(folder.threshold);
            const int real = folder.size * folder.scale;
            // Drawings fit any size, but the one meant for this size on screen
            // has the right amount of detail. Bitmaps are better shrunk than enlarged.
            const std::uint32_t svg = exact ? 0 : 2 * group + (any_size ? 1 : 2 * off);
            const std::uint32_t png = exact   ? 0
                                      : close ? group + off
                                      : real >= pixels
                                          ? 3 * group + static_cast<std::uint32_t>(real - pixels)
                                          : 4 * group + static_cast<std::uint32_t>(pixels - real);
            const auto index = static_cast<std::uint16_t>(i);
            theme.candidates.push_back({.rank = png, .folder = index, .svg = false});
            theme.candidates.push_back({.rank = svg, .folder = index, .svg = true});
        }
        std::ranges::stable_sort(theme.candidates, {}, &Candidate::rank);
    }
    std::string path;
    for (const auto &candidate : theme.candidates) {
        auto &folder = theme.folders[candidate.folder];
        if (folder.content == Folder::Content::unknown) {
            folder.content = has_files(folder.path) ? Folder::Content::some : Folder::Content::none;
        }
        if (folder.content == Folder::Content::none) {
            continue;
        }
        path = folder.path;
        path += '/';
        path += name;
        path += candidate.svg ? ".svg" : ".png";
        if (exists(path)) {
            return path;
        }
    }
    return {};
}

std::optional<std::string> IconThemes::find_loose(std::string_view name) const {
    for (const auto *places : {&folders_, &loose_}) {
        for (const auto &folder : *places) {
            for (const auto *extension : {".svg", ".png"}) {
                auto path = folder + "/" + std::string(name) + extension;
                if (exists(path)) {
                    return path;
                }
            }
        }
    }
    return {};
}

std::optional<std::string> IconThemes::search_theme(std::string_view name, std::string_view wanted,
                                                    int size, int pixels, int scale,
                                                    std::vector<std::string_view> &done) {
    if (done.size() >= chain_limit || std::ranges::contains(done, name)) {
        return {};
    }
    done.push_back(name);
    Theme *found = theme(name);
    if (found == nullptr) {
        return {};
    }
    auto path = find_in(*found, wanted, size, pixels, scale);
    for (std::size_t i = 0; !path && i < found->parents.size(); ++i) {
        if (found->parents[i] != "hicolor") {
            path = search_theme(found->parents[i], wanted, size, pixels, scale, done);
        }
    }
    return path;
}

std::optional<std::string> IconThemes::find(const Query &query) {
    drop_missing();
    if (!query.folder.empty()) {
        if (!extra_ || extra_folder_ != query.folder) {
            extra_folder_ = query.folder;
            auto folders = folders_;
            folders.insert(folders.begin(), extra_folder_);
            extra_ = std::make_unique<IconThemes>(std::move(folders), loose_);
        }
        auto inner = query;
        inner.folder = {};
        return extra_->find(inner);
    }
    auto name = query.name;
    if (!plain(name)) {
        return {};
    }
    const int size = std::clamp(query.size, 1, size_limit);
    const int pixels = to_pixels(size, query.scale);
    const int scale = static_cast<int>(std::ceil(std::clamp(query.scale, 1.0F, 16.0F)));
    const auto search = [&](std::string_view wanted) -> std::optional<std::string> {
        // Each theme before its parents, and hicolor after all others.
        std::vector<std::string_view> done;
        for (const auto name : {query.theme, std::string_view("hicolor")}) {
            if (auto path = search_theme(name, wanted, size, pixels, scale, done)) {
                return path;
            }
        }
        return find_loose(wanted);
    };
    if (auto path = search(name)) {
        return path;
    }
    // Some programs name the file instead of the icon.
    if (name.ends_with(".png") || name.ends_with(".svg") || name.ends_with(".xpm")) {
        name.remove_suffix(4);
        return name.empty() ? std::nullopt : search(name);
    }
    if (!query.generic) {
        return {};
    }
    constexpr std::string_view symbolic = "-symbolic";
    const auto ending = name.ends_with(symbolic) ? symbolic : std::string_view();
    auto base = name.substr(0, name.size() - ending.size());
    for (auto dash = base.rfind('-'); dash != std::string_view::npos && dash > 0;
         dash = base.rfind('-')) {
        base = base.substr(0, dash);
        if (auto path = search(std::string(base).append(ending))) {
            return path;
        }
    }
    return {};
}

} // namespace minnow::image
