#include "image/program/decode.hpp"

#include <algorithm>
#include <array>
#include <cstring>
#include <memory>
#include <png.h>
#include <turbojpeg.h>
#include <utility>
#include <vector>
#include <webp/decode.h>
#include <webp/demux.h>

namespace minnow::image {
namespace {

// The most pixels a file may have before it is shrunk. Limits::image_bytes is
// about what the shell gets.
constexpr std::int64_t source_pixels = std::int64_t{8192} * 8192;
constexpr std::int64_t source_side = 32768;

const std::uint8_t *bytes(std::span<const std::byte> file) {
    return reinterpret_cast<const std::uint8_t *>(file.data());
}

Result<void> check_size(std::int64_t width, std::int64_t height) {
    if (width <= 0 || height <= 0) {
        return failure("The picture is empty");
    }
    if (width > source_side || height > source_side || width * height > source_pixels) {
        return failure("The picture is too large, with " + std::to_string(width) + " x " +
                       std::to_string(height) + " pixels");
    }
    return {};
}

Result<Decoded> finish(Pixels pixels, int natural_width, int natural_height, const Target &target) {
    auto result = fit(std::move(pixels), natural_width, natural_height, target);
    if (!result) {
        return std::unexpected(std::move(result.error()));
    }
    return Decoded{.pixels = std::move(*result),
                   .natural_width = natural_width,
                   .natural_height = natural_height};
}

} // namespace

Result<Decoded> decode_png(std::span<const std::byte> file, const Target &target) {
    png_image image{};
    image.version = PNG_IMAGE_VERSION;
    const auto broken = [&image] {
        auto error = failure(std::string("The PNG file is broken: ") + image.message);
        png_image_free(&image);
        return error;
    };
    if (png_image_begin_read_from_memory(&image, file.data(), file.size()) == 0) {
        return broken();
    }
    if (auto allowed = check_size(image.width, image.height); !allowed) {
        png_image_free(&image);
        return std::unexpected(std::move(allowed.error()));
    }
    const bool see_through = (image.format & PNG_FORMAT_FLAG_ALPHA) != 0;
    image.format = PNG_FORMAT_BGRA;
    const int width = static_cast<int>(image.width);
    const int height = static_cast<int>(image.height);
    auto pixels = Pixels::create(width, height);
    if (!pixels) {
        png_image_free(&image);
        return std::unexpected(std::move(pixels.error()));
    }
    if (png_image_finish_read(&image, nullptr, pixels->data(), 0, nullptr) == 0) {
        return broken();
    }
    if (see_through) {
        for (auto &pixel : std::span(pixels->data(), pixels->size())) {
            pixel = premultiply(pixel >> 16 & 0xff, pixel >> 8 & 0xff, pixel & 0xff, pixel >> 24);
        }
    }
    return finish(std::move(*pixels), width, height, target);
}

namespace {

// How a camera was held, from 1 to 8 as in the Exif standard.
int orientation(std::span<const std::uint8_t> file) {
    // The Exif data is a small TIFF file inside one of the first segments.
    std::span<const std::uint8_t> tiff;
    for (std::size_t at = 2; at + 4 <= file.size() && file[at] == 0xff;) {
        const std::uint8_t marker = file[at + 1];
        const std::size_t size = static_cast<std::size_t>(file[at + 2]) << 8 | file[at + 3];
        if (marker == 0xda || size < 2 || at + 2 + size > file.size()) {
            break;
        }
        const auto segment = file.subspan(at + 4, size - 2);
        constexpr std::array<std::uint8_t, 6> name{'E', 'x', 'i', 'f', 0, 0};
        if (marker == 0xe1 && segment.size() > name.size() &&
            std::ranges::equal(segment.first(name.size()), name)) {
            tiff = segment.subspan(name.size());
            break;
        }
        at += 2 + size;
    }
    if (tiff.size() < 8 || (tiff[0] != 'I' && tiff[0] != 'M')) {
        return 1;
    }
    const auto number = [&](std::size_t at, std::size_t size) -> std::size_t {
        std::size_t value = 0;
        for (std::size_t i = 0; i < size && at + size <= tiff.size(); ++i) {
            value = value << 8 | tiff[tiff[0] == 'M' ? at + i : at + size - 1 - i];
        }
        return value;
    };
    const std::size_t table = number(4, 4);
    const std::size_t count = number(table, 2);
    for (std::size_t i = 0; i < count; ++i) {
        const std::size_t entry = table + 2 + 12 * i;
        if (entry + 12 > tiff.size()) {
            break;
        }
        if (constexpr std::size_t orientation_tag = 0x112; number(entry, 2) == orientation_tag) {
            const auto value = static_cast<int>(number(entry + 8, 2));
            return value >= 1 && value <= 8 ? value : 1;
        }
    }
    return 1;
}

Result<Pixels> turn(Pixels source, int orientation) {
    if (orientation == 1) {
        return source;
    }
    const bool sideways = orientation >= 5;
    const int width = source.width();
    const int height = source.height();
    auto result = Pixels::create(sideways ? height : width, sideways ? width : height);
    if (!result) {
        return result;
    }
    for (int y = 0; y < result->height(); ++y) {
        for (int x = 0; x < result->width(); ++x) {
            int from_x = sideways ? y : x;
            int from_y = sideways ? x : y;
            if (orientation == 2 || orientation == 3 || orientation == 7 || orientation == 8) {
                from_x = width - 1 - from_x;
            }
            if (orientation == 3 || orientation == 4 || orientation == 6 || orientation == 7) {
                from_y = height - 1 - from_y;
            }
            result->data()[std::ptrdiff_t{y} * result->width() + x] =
                source.data()[std::ptrdiff_t{from_y} * width + from_x];
        }
    }
    return result;
}

} // namespace

Result<Decoded> decode_jpeg(std::span<const std::byte> file, const Target &target) {
    const std::unique_ptr<void, int (*)(tjhandle)> decoder(tjInitDecompress(), tjDestroy);
    if (!decoder) {
        return failure("Could not start the JPEG decoder");
    }
    const auto broken = [&decoder] {
        return failure(std::string("The JPEG file is broken: ") + tjGetErrorStr2(decoder.get()));
    };
    int width = 0;
    int height = 0;
    int subsampling = 0;
    int colors = 0;
    const auto size = static_cast<unsigned long>(file.size());
    if (tjDecompressHeader3(decoder.get(), bytes(file), size, &width, &height, &subsampling,
                            &colors) != 0 &&
        tjGetErrorCode(decoder.get()) != TJERR_WARNING) {
        return broken();
    }
    if (auto allowed = check_size(width, height); !allowed) {
        return std::unexpected(std::move(allowed.error()));
    }
    const int turned = orientation({bytes(file), file.size()});
    const int natural_width = turned >= 5 ? height : width;
    const int natural_height = turned >= 5 ? width : height;

    // JPEG files can be decoded at a fraction of their size for little work.
    // Twice the needed size leaves enough detail to shrink the rest well.
    const auto wanted = place(natural_width, natural_height, false, target);
    const double needed = std::min(1.0, 2 * wanted.picture_width / natural_width);
    int count = 0;
    const tjscalingfactor *factors = tjGetScalingFactors(&count);
    tjscalingfactor best{1, 1};
    for (const auto &factor : std::span(factors, static_cast<std::size_t>(std::max(count, 0)))) {
        if (factor.num <= factor.denom && factor.num >= needed * factor.denom &&
            factor.num * best.denom < best.num * factor.denom) {
            best = factor;
        }
    }
    const int scaled_width = TJSCALED(width, best);
    const int scaled_height = TJSCALED(height, best);
    auto pixels = Pixels::create(scaled_width, scaled_height);
    if (!pixels) {
        return std::unexpected(std::move(pixels.error()));
    }
    const bool inks = colors == TJCS_CMYK || colors == TJCS_YCCK;
    if (tjDecompress2(decoder.get(), bytes(file), size,
                      reinterpret_cast<unsigned char *>(pixels->data()), scaled_width, 0,
                      scaled_height, inks ? TJPF_CMYK : TJPF_BGRA, TJFLAG_LIMITSCANS) != 0 &&
        // Files with a small flaw still have a picture worth showing.
        tjGetErrorCode(decoder.get()) != TJERR_WARNING) {
        return broken();
    }
    if (inks) {
        // Stored upside down by nearly every program, so 255 means no ink.
        for (auto &pixel : std::span(pixels->data(), pixels->size())) {
            const auto ink = std::bit_cast<std::array<std::uint8_t, 4>>(pixel);
            pixel = premultiply(ink[0] * ink[3] / 255U, ink[1] * ink[3] / 255U,
                                ink[2] * ink[3] / 255U, 255);
        }
    }
    auto upright = turn(std::move(*pixels), turned);
    if (!upright) {
        return std::unexpected(std::move(upright.error()));
    }
    return finish(std::move(*upright), natural_width, natural_height, target);
}

Result<Decoded> decode_webp(std::span<const std::byte> file, const Target &target) {
    WebPBitstreamFeatures features;
    if (WebPGetFeatures(bytes(file), file.size(), &features) != VP8_STATUS_OK) {
        return failure("The WebP file is broken");
    }
    if (auto allowed = check_size(features.width, features.height); !allowed) {
        return std::unexpected(std::move(allowed.error()));
    }
    auto pixels = Pixels::create(features.width, features.height);
    if (!pixels) {
        return std::unexpected(std::move(pixels.error()));
    }
    auto *data = reinterpret_cast<std::uint8_t *>(pixels->data());
    const int stride = features.width * 4;
    if (features.has_animation != 0) {
        const WebPData whole{.bytes = bytes(file), .size = file.size()};
        WebPAnimDecoderOptions options;
        if (WebPAnimDecoderOptionsInit(&options) == 0) {
            return failure("Could not start the WebP decoder");
        }
        options.color_mode = MODE_bgrA;
        const std::unique_ptr<WebPAnimDecoder, decltype(&WebPAnimDecoderDelete)> decoder(
            WebPAnimDecoderNew(&whole, &options), WebPAnimDecoderDelete);
        std::uint8_t *frame = nullptr;
        int time = 0;
        if (!decoder || WebPAnimDecoderGetNext(decoder.get(), &frame, &time) == 0) {
            return failure("The WebP file is broken");
        }
        std::memcpy(data, frame, pixels->bytes());
    } else {
        WebPDecoderConfig config;
        if (WebPInitDecoderConfig(&config) == 0) {
            return failure("Could not start the WebP decoder");
        }
        config.output.colorspace = MODE_bgrA;
        config.output.is_external_memory = 1;
        config.output.u.RGBA = {.rgba = data, .stride = stride, .size = pixels->bytes()};
        if (WebPDecode(bytes(file), file.size(), &config) != VP8_STATUS_OK) {
            return failure("The WebP file is broken");
        }
    }
    return finish(std::move(*pixels), features.width, features.height, target);
}

} // namespace minnow::image
