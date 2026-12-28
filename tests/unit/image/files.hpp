#pragma once

#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <gtest/gtest.h>
#include <png.h>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace minnow::image {

// A folder that is gone after the test.
class TemporaryFolder {
  public:
    explicit TemporaryFolder(const std::string &parent = testing::TempDir()) {
        std::string name = parent + "/minnow-image-XXXXXX";
        EXPECT_NE(mkdtemp(name.data()), nullptr);
        path_ = name;
    }
    ~TemporaryFolder() {
        std::error_code ignored;
        std::filesystem::remove_all(path_, ignored);
    }
    TemporaryFolder(const TemporaryFolder &) = delete;
    TemporaryFolder &operator=(const TemporaryFolder &) = delete;

    const std::string &path() const { return path_; }
    // Creates the folders on the way. Returns the full path.
    std::string write(const std::string &name, std::string_view content) const {
        const auto path = std::filesystem::path(path_) / name;
        std::filesystem::create_directories(path.parent_path());
        std::FILE *file = std::fopen(path.c_str(), "wb");
        EXPECT_NE(file, nullptr) << path;
        if (file != nullptr) {
            EXPECT_EQ(std::fwrite(content.data(), 1, content.size(), file), content.size());
            std::fclose(file);
        }
        return path;
    }

  private:
    std::string path_;
};

// Pixels are 0xaarrggbb, not premultiplied.
inline std::string make_png(int width, int height, const std::vector<std::uint32_t> &pixels) {
    png_image image{};
    image.version = PNG_IMAGE_VERSION;
    image.width = static_cast<png_uint_32>(width);
    image.height = static_cast<png_uint_32>(height);
    image.format = PNG_FORMAT_BGRA;
    png_alloc_size_t size = 0;
    png_image_write_to_memory(&image, nullptr, &size, 0, pixels.data(), 0, nullptr);
    std::string file(size, '\0');
    EXPECT_NE(png_image_write_to_memory(&image, file.data(), &size, 0, pixels.data(), 0, nullptr),
              0);
    file.resize(size);
    return file;
}

inline std::string make_png(int width, int height, std::uint32_t color) {
    return make_png(
        width, height,
        std::vector(static_cast<std::size_t>(width) * static_cast<std::size_t>(height), color));
}

inline std::string make_svg(std::string_view content, std::string_view attributes) {
    return "<svg xmlns=\"http://www.w3.org/2000/svg\" "
           "xmlns:xlink=\"http://www.w3.org/1999/xlink\" " +
           std::string(attributes) + ">" + std::string(content) + "</svg>";
}

// Fills everything, whatever the size.
inline std::string make_svg(std::string_view color) {
    return make_svg("<rect width=\"16\" height=\"16\" fill=\"" + std::string(color) + "\"/>",
                    "viewBox=\"0 0 16 16\"");
}

inline std::span<const std::byte> as_bytes(std::string_view text) {
    return std::as_bytes(std::span(text));
}

} // namespace minnow::image
