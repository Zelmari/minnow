#pragma once

#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace minnow::image {

// Finds the file for an icon name, following the freedesktop icon theme
// specification. It keeps what it learned about the themes, so make a new one
// for each run.
class IconThemes {
  public:
    // Folders that hold themes, the most important first, and folders with
    // single icons that count if no theme has the icon.
    IconThemes(std::vector<std::string> folders, std::vector<std::string> loose);
    ~IconThemes();
    // The folders from the environment, whether they exist or not.
    static IconThemes from_environment();
    // All of them. Nothing has looked at them before the first search.
    std::vector<std::string> places() const;
    IconThemes(IconThemes &&) noexcept;
    IconThemes &operator=(IconThemes &&) noexcept;

    struct Query {
        std::string_view name;
        std::string_view theme = {};
        // As on screen, before the scale.
        int size = 0;
        float scale = 1;
        // Another folder to look in first.
        std::string_view folder = {};
        // Try "a-b" and "a" if there is no "a-b-c".
        bool generic = false;
    };
    // The path of a PNG or SVG file.
    std::optional<std::string> find(const Query &query);

  private:
    struct Folder;
    struct Theme;
    // A file that may exist, and how well it would fit. Lower is better.
    struct Candidate {
        std::uint32_t rank;
        std::uint16_t folder;
        bool svg;
    };

    // Null if there is no such theme.
    Theme *theme(std::string_view name);
    // In this theme or its parents, except hicolor. done holds the themes already searched.
    std::optional<std::string> search_theme(std::string_view name, std::string_view wanted,
                                            int size, int pixels, int scale,
                                            std::vector<std::string_view> &done);
    std::optional<std::string> find_in(Theme &theme, std::string_view name, int size, int pixels,
                                       int scale);
    std::optional<std::string> find_loose(std::string_view name) const;
    void drop_missing();

    std::vector<std::string> folders_;
    std::vector<std::string> loose_;
    bool dropped_ = false;
    std::vector<std::unique_ptr<Theme>> themes_;
    // For icons that bring a folder.
    std::string extra_folder_;
    std::unique_ptr<IconThemes> extra_;
};

} // namespace minnow::image
