#include "support/picture.hpp"

#include <algorithm>
#include <cstdlib>
#include <filesystem>
#include <png.h>

namespace minnow::test {
namespace {

std::uint32_t channel(std::uint32_t pixel, int shift) {
    return pixel >> shift & 255;
}

Picture differences(const Picture &a, const Picture &b) {
    Picture result(a.width, a.height, 0xff000000);
    for (std::size_t i = 0; i < a.pixels.size(); i++) {
        for (const int shift : {0, 8, 16, 24}) {
            const int apart = std::abs(static_cast<int>(channel(a.pixels[i], shift)) -
                                       static_cast<int>(channel(b.pixels[i], shift)));
            // Alpha shows up in all colors. Small differences are made visible.
            const auto shown = static_cast<std::uint32_t>(std::min(255, apart * 16));
            const std::uint32_t color = shift == 24 ? shown * 0x010101 : shown << shift;
            for (const int part : {0, 8, 16}) {
                const std::uint32_t now = channel(result.pixels[i], part);
                const std::uint32_t more = std::max(now, channel(color, part));
                result.pixels[i] = (result.pixels[i] & ~(255U << part)) | more << part;
            }
        }
    }
    return result;
}

} // namespace

Result<void> write_png(const std::string &path, const Picture &picture) {
    std::error_code ignored;
    std::filesystem::create_directories(std::filesystem::path(path).parent_path(), ignored);
    std::vector<std::uint8_t> bytes;
    bytes.reserve(picture.pixels.size() * 4);
    for (const std::uint32_t pixel : picture.pixels) {
        const std::uint32_t alpha = pixel >> 24;
        for (const int shift : {16, 8, 0}) {
            const std::uint32_t color = channel(pixel, shift);
            bytes.push_back(static_cast<std::uint8_t>(
                alpha == 0 ? 0 : std::min(255U, (color * 255 + alpha / 2) / alpha)));
        }
        bytes.push_back(static_cast<std::uint8_t>(alpha));
    }
    png_image image{};
    image.version = PNG_IMAGE_VERSION;
    image.width = static_cast<png_uint_32>(picture.width);
    image.height = static_cast<png_uint_32>(picture.height);
    image.format = PNG_FORMAT_RGBA;
    if (png_image_write_to_file(&image, path.c_str(), 0, bytes.data(), 0, nullptr) == 0) {
        return failure("Could not write " + path + ": " + image.message);
    }
    return {};
}

Result<Picture> read_png(const std::string &path) {
    png_image image{};
    image.version = PNG_IMAGE_VERSION;
    if (png_image_begin_read_from_file(&image, path.c_str()) == 0) {
        return failure("Could not read " + path + ": " + image.message);
    }
    image.format = PNG_FORMAT_RGBA;
    std::vector<std::uint8_t> bytes(PNG_IMAGE_SIZE(image));
    if (png_image_finish_read(&image, nullptr, bytes.data(), 0, nullptr) == 0) {
        return failure("Could not read " + path + ": " + image.message);
    }
    Picture picture(static_cast<int>(image.width), static_cast<int>(image.height));
    for (std::size_t i = 0; i < picture.pixels.size(); i++) {
        const std::uint8_t *from = bytes.data() + i * 4;
        const std::uint32_t alpha = from[3];
        std::uint32_t pixel = alpha;
        for (int color = 0; color < 3; color++) {
            pixel = pixel << 8 | (from[color] * alpha + 127) / 255;
        }
        picture.pixels[i] = pixel;
    }
    return picture;
}

Difference difference(const Picture &a, const Picture &b, int more_than) {
    Difference result;
    double sum = 0;
    for (int y = 0; y < a.height; y++) {
        for (int x = 0; x < a.width; x++) {
            int here = 0;
            for (const int shift : {0, 8, 16, 24}) {
                const int apart = std::abs(static_cast<int>(channel(a.at(x, y), shift)) -
                                           static_cast<int>(channel(b.at(x, y), shift)));
                sum += apart;
                here = std::max(here, apart);
            }
            result.pixels += here > more_than ? 1 : 0;
            if (here > result.largest) {
                result.largest = here;
                result.x = x;
                result.y = y;
            }
        }
    }
    result.average = a.pixels.empty() ? 0 : sum / static_cast<double>(a.pixels.size() * 4);
    return result;
}

testing::AssertionResult same_picture(const std::string &name, const Picture &actual,
                                      const Picture &expected, Tolerance tolerance) {
    const auto save = [&](const std::string &kind, const Picture &picture) {
        static_cast<void>(write_png("failed/" + name + "-" + kind + ".png", picture));
    };
    if (actual.width != expected.width || actual.height != expected.height) {
        save("actual", actual);
        return testing::AssertionFailure()
               << name << " is " << actual.width << "x" << actual.height << " instead of "
               << expected.width << "x" << expected.height;
    }
    const Difference found = difference(actual, expected, tolerance.level);
    if (found.pixels <= tolerance.pixels) {
        return testing::AssertionSuccess();
    }
    save("actual", actual);
    save("expected", expected);
    save("difference", differences(actual, expected));
    return testing::AssertionFailure()
           << name << ": " << found.pixels << " pixels differ by more than " << tolerance.level
           << ", the most by " << found.largest << " at " << found.x << "," << found.y << ". See "
           << (std::filesystem::current_path() / "failed" / name).string() << "-*.png";
}

testing::AssertionResult matches_picture(const std::string &name, const Picture &actual,
                                         Tolerance tolerance) {
    const std::string path = std::string(MINNOW_PICTURES) + "/" + name + ".png";
    // NOLINTNEXTLINE(concurrency-mt-unsafe)
    if (std::getenv("MINNOW_UPDATE_PICTURES") != nullptr) {
        const auto written = write_png(path, actual);
        return written ? testing::AssertionSuccess()
                       : testing::AssertionFailure() << written.error().message;
    }
    const auto expected = read_png(path);
    if (!expected) {
        static_cast<void>(write_png("failed/" + name + "-actual.png", actual));
        return testing::AssertionFailure()
               << expected.error().message
               << ". To accept the new picture, run the test with MINNOW_UPDATE_PICTURES=1.";
    }
    return same_picture(name, actual, *expected, tolerance);
}

} // namespace minnow::test
