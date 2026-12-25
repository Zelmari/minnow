#include "files.hpp"
#include "image/program/decode.hpp"

#include <algorithm>
#include <array>
#include <dirent.h>
#include <gtest/gtest.h>
#include <string>
#include <turbojpeg.h>
#include <vector>
#include <webp/encode.h>
#include <webp/mux.h>

namespace minnow::image {
namespace {

constexpr Target icon{.width = 32, .height = 32, .fit = Fit::icon};

std::uint32_t at(const Decoded &decoded, int x, int y) {
    return decoded.pixels.data()[std::ptrdiff_t{y} * decoded.pixels.width() + x];
}

void expect_near(std::uint32_t pixel, std::uint32_t wanted, int distance) {
    for (const int shift : {0, 8, 16, 24}) {
        EXPECT_NEAR(static_cast<int>(pixel >> shift & 0xff),
                    static_cast<int>(wanted >> shift & 0xff), distance)
            << std::hex << pixel << " instead of " << wanted;
    }
}

// The left half red, the right half blue.
std::vector<std::uint32_t> halves(int width, int height) {
    std::vector<std::uint32_t> pixels;
    for (int y = 0; y < height; ++y) {
        for (int x = 0; x < width; ++x) {
            pixels.push_back(x < width / 2 ? 0xffff0000 : 0xff0000ff);
        }
    }
    return pixels;
}

std::string make_jpeg(int width, int height, const std::vector<std::uint32_t> &pixels,
                      int format = TJPF_BGRA) {
    tjhandle encoder = tjInitCompress();
    unsigned char *data = nullptr;
    unsigned long size = 0;
    EXPECT_EQ(tjCompress2(encoder, reinterpret_cast<const unsigned char *>(pixels.data()), width, 0,
                          height, format, &data, &size, TJSAMP_444, 95, 0),
              0);
    std::string file(reinterpret_cast<const char *>(data), size);
    tjFree(data);
    tjDestroy(encoder);
    return file;
}

// Puts the Exif data of a camera behind the start of the file.
std::string with_orientation(const std::string &jpeg, char orientation) {
    using namespace std::string_literals;
    const std::string exif =
        "Exif\0\0MM\0*\0\0\0\x08\0\x01\x01\x12\0\x03\0\0\0\x01\0"s + orientation + "\0\0\0\0\0\0"s;
    const auto size = static_cast<char>(exif.size() + 2);
    return jpeg.substr(0, 2) + "\xff\xe1\0"s + size + exif + jpeg.substr(2);
}

std::string make_webp(int width, int height, const std::vector<std::uint32_t> &pixels) {
    std::uint8_t *data = nullptr;
    const std::size_t size = WebPEncodeLosslessBGRA(
        reinterpret_cast<const std::uint8_t *>(pixels.data()), width, height, width * 4, &data);
    std::string file(reinterpret_cast<const char *>(data), size);
    WebPFree(data);
    return file;
}

std::string make_animation(int side, std::initializer_list<std::uint32_t> colors) {
    WebPAnimEncoder *encoder = WebPAnimEncoderNew(side, side, nullptr);
    int time = 0;
    for (const auto color : colors) {
        WebPPicture picture;
        WebPPictureInit(&picture);
        picture.use_argb = 1;
        picture.width = picture.height = side;
        EXPECT_NE(WebPPictureAlloc(&picture), 0);
        std::fill_n(picture.argb, picture.argb_stride * side, color);
        EXPECT_NE(WebPAnimEncoderAdd(encoder, &picture, time, nullptr), 0);
        WebPPictureFree(&picture);
        time += 100;
    }
    WebPAnimEncoderAdd(encoder, nullptr, time, nullptr);
    WebPData data;
    WebPDataInit(&data);
    EXPECT_NE(WebPAnimEncoderAssemble(encoder, &data), 0);
    std::string file(reinterpret_cast<const char *>(data.bytes), data.size);
    WebPDataClear(&data);
    WebPAnimEncoderDelete(encoder);
    return file;
}

class DecodeTest : public testing::Test {
  protected:
    static void SetUpTestSuite() { ASSERT_TRUE(load_svg()); }
    static Decoded decoded(std::string_view file, const Target &target = icon,
                           std::optional<std::uint32_t> color = {}) {
        auto result = decode(as_bytes(file), target, color);
        EXPECT_TRUE(result) << result.error().message;
        return result ? std::move(*result) : Decoded{};
    }
};

TEST_F(DecodeTest, Png) {
    const auto result = decoded(make_png(64, 32, 0x80ff0000));
    EXPECT_EQ(result.natural_width, 64);
    EXPECT_EQ(result.natural_height, 32);
    EXPECT_EQ(result.pixels.width(), 32);
    EXPECT_EQ(at(result, 0, 0), 0U);
    EXPECT_EQ(at(result, 16, 16), 0x80800000U);
}

TEST_F(DecodeTest, Jpeg) {
    // Large enough to be decoded at a fraction of its size.
    const auto result = decoded(make_jpeg(640, 640, halves(640, 640)));
    EXPECT_EQ(result.natural_width, 640);
    EXPECT_EQ(result.pixels.width(), 32);
    expect_near(at(result, 4, 16), 0xffff0000, 6);
    expect_near(at(result, 28, 16), 0xff0000ff, 6);
    const auto whole = decoded(make_jpeg(101, 53, halves(101, 53)), {});
    EXPECT_EQ(whole.pixels.width(), 101);
    EXPECT_EQ(whole.pixels.height(), 53);
}

TEST_F(DecodeTest, JpegsStandUpright) {
    constexpr std::uint32_t red = 0xffff0000;
    constexpr std::uint32_t green = 0xff00ff00;
    constexpr std::uint32_t blue = 0xff0000ff;
    constexpr std::uint32_t white = 0xffffffff;
    // Red and green above blue and white.
    std::vector<std::uint32_t> pixels;
    for (int y = 0; y < 32; ++y) {
        for (int x = 0; x < 64; ++x) {
            pixels.push_back(y < 16 ? (x < 32 ? red : green) : (x < 32 ? blue : white));
        }
    }
    const auto file = make_jpeg(64, 32, pixels);
    struct Case {
        char orientation;
        int width;
        std::uint32_t top_left, top_right;
    };
    for (const auto &[orientation, width, left, right] :
         {Case{1, 64, red, green}, Case{2, 64, green, red}, Case{3, 64, white, blue},
          Case{4, 64, blue, white}, Case{5, 32, red, blue}, Case{6, 32, blue, red},
          Case{7, 32, white, green}, Case{8, 32, green, white}, Case{9, 64, red, green}}) {
        SCOPED_TRACE(static_cast<int>(orientation));
        const auto result = decoded(with_orientation(file, orientation), {});
        EXPECT_EQ(result.pixels.width(), width);
        EXPECT_EQ(result.natural_width, width);
        expect_near(at(result, 2, 2), left, 6);
        expect_near(at(result, result.pixels.width() - 3, 2), right, 6);
    }
}

TEST_F(DecodeTest, JpegsForPrinting) {
    // Stored inverted, so this is full magenta and yellow.
    const auto result =
        decoded(make_jpeg(32, 32, std::vector<std::uint32_t>(1024, 0xff0000ff), TJPF_CMYK));
    expect_near(at(result, 16, 16), 0xffff0000, 6);
}

TEST_F(DecodeTest, Webp) {
    const auto result = decoded(make_webp(32, 32, std::vector<std::uint32_t>(1024, 0x80ff0000)));
    expect_near(at(result, 16, 16), 0x80800000, 1);
    // An animation shows its first picture.
    const auto still = decoded(make_animation(32, {0xff00ff00, 0xffff0000, 0xff0000ff}));
    expect_near(at(still, 16, 16), 0xff00ff00, 6);
}

TEST_F(DecodeTest, Svg) {
    EXPECT_EQ(at(decoded(make_svg("#336699")), 31, 31), 0xff336699U);
    const auto wide = decoded(make_svg("<rect width='20' height='10'/>", "width='20' height='10'"));
    EXPECT_EQ(wide.natural_width, 20);
    EXPECT_EQ(at(wide, 16, 2), 0U) << "it is centered";
    EXPECT_EQ(at(wide, 16, 16), 0xff000000U);
    const auto natural =
        decoded(make_svg("<rect width='20' height='10'/>", "viewBox='0 0 20 10'"), {.scale = 2});
    EXPECT_EQ(natural.pixels.width(), 40);
    EXPECT_EQ(natural.pixels.height(), 20);
    const auto cut = decoded(make_svg("<rect width='10' height='10'/>", "viewBox='0 0 30 10'"),
                             {.width = 10, .height = 10, .fit = Fit::cover});
    EXPECT_EQ(cut.pixels.width(), 10);
    EXPECT_EQ(at(cut, 5, 5), 0U) << "the middle is empty";
    decoded(make_svg("<rect width='20' height='10'/>", ""));
    decoded("<?xml version='1.0'?><!-- " + std::string(5000, 'x') + " -->" + make_svg("red"));
}

TEST_F(DecodeTest, SvgsFollowAColorScheme) {
    const auto file = make_svg("<style>.ColorScheme-Text{color:#232629;}</style>"
                               "<rect width='9' height='9' class='ColorScheme-Text' "
                               "style='fill:currentColor'/>",
                               "viewBox='0 0 9 9'");
    const auto plain = decoded(file);
    EXPECT_EQ(at(plain, 16, 16), 0xff232629U);
    EXPECT_TRUE(plain.follows_color);
    const auto colored = decoded(file, icon, 0x00ff80);
    EXPECT_EQ(at(colored, 16, 16), 0xff00ff80U);
    EXPECT_TRUE(colored.follows_color);
    EXPECT_FALSE(decoded(make_svg("red"), icon, 0x00ff80).follows_color);
}

TEST_F(DecodeTest, SvgsCannotReadOtherFiles) {
    const TemporaryFolder files;
    const auto red = files.write("red.png", make_png(9, 9, 0xffff0000));
    const auto drawing = files.write("red.svg", make_svg("red"));
    const std::string box = "viewBox='0 0 9 9'";
    for (const auto &address :
         {red, "file://" + red, drawing, "file://" + drawing, std::string("red.png")}) {
        const auto image = "<image width='9' height='9' xlink:href='" + address + "'/>";
        EXPECT_EQ(at(decoded(make_svg(image, box)), 16, 16), 0U) << address;
        const auto use = "<use xlink:href='" + address + "#x'/>";
        EXPECT_EQ(at(decoded(make_svg(use, box)), 16, 16), 0U) << address;
        const auto style = "<style>@import url('" + address + "');</style>";
        EXPECT_EQ(at(decoded(make_svg(style, box)), 16, 16), 0U) << address;
        const auto include = "<xi:include xmlns:xi='http://www.w3.org/2001/XInclude' href='" +
                             address + "' parse='text'/>";
        const auto included = decode(as_bytes(make_svg(include, box)), icon, {});
        EXPECT_TRUE(!included || at(*included, 16, 16) == 0) << address;
    }
    const auto entity =
        "<!DOCTYPE svg [<!ENTITY x SYSTEM 'file://" + drawing + "'>]>" + make_svg("&x;", box);
    const auto expanded = decode(as_bytes(entity), icon, {});
    EXPECT_TRUE(!expanded || at(*expanded, 16, 16) == 0);
}

TEST_F(DecodeTest, FiltersDoNotStartAThreadForEachProcessor) {
    decoded(make_svg("<filter id='a'><feGaussianBlur stdDeviation='2'/></filter>"
                     "<rect width='9' height='9' filter='url(#a)'/>",
                     "viewBox='0 0 9 9'"),
            {.width = 500, .height = 500, .fit = Fit::icon});
    int threads = 0;
    DIR *folder = opendir("/proc/self/task");
    while (const auto *entry = readdir(folder)) {
        threads += entry->d_name[0] == '.' ? 0 : 1;
    }
    closedir(folder);
    EXPECT_LE(threads, 2);
}

TEST_F(DecodeTest, HugeSizesAreRefusedBeforeMemoryIsUsed) {
    auto png = make_png(8, 8, 0xffffffff);
    // The size follows the file's name and the header's name. The checksum is
    // wrong then, which libpng only notices later or not at all.
    png.replace(16, 8, std::string("\x00\x0f\x42\x40\x00\x0f\x42\x40", 8));
    EXPECT_FALSE(decode(as_bytes(png), icon, {}));
    auto jpeg = make_jpeg(16, 16, halves(16, 16));
    const auto frame = jpeg.find("\xff\xc0");
    ASSERT_NE(frame, std::string::npos);
    jpeg.replace(frame + 5, 4, "\x7f\xff\x7f\xff");
    const auto huge = decode(as_bytes(jpeg), icon, {});
    ASSERT_FALSE(huge);
    EXPECT_NE(huge.error().message.find("too large"), std::string::npos);
    // Drawings have no size of their own that would matter.
    EXPECT_EQ(decoded(make_svg("", "width='1e9' height='1e9'")).pixels.width(), 32);
    const auto natural = decoded(make_svg("", "width='1e9' height='1e9'"), {});
    EXPECT_TRUE(size_allowed(natural.pixels.width(), natural.pixels.height()));
}

TEST_F(DecodeTest, BrokenFilesAreErrors) {
    std::vector<std::string> files{"",
                                   "x",
                                   "GIF89a",
                                   "<svg",

                                   "<html></html>",
                                   "\x1f\x8b broken",
                                   "\x89PNG\r\n\x1a\n",
                                   "\xff\xd8\xff",
                                   "RIFF1234WEBP"};
    for (const auto &file : files) {
        const auto result = decode(as_bytes(file), icon, {});
        ASSERT_FALSE(result) << file;
        EXPECT_FALSE(result.error().message.empty());
    }
    // Damage everywhere. Whatever comes out, nothing may crash.
    for (const auto &file :
         {make_png(40, 40, halves(40, 40)), make_jpeg(40, 40, halves(40, 40)),
          with_orientation(make_jpeg(40, 40, halves(40, 40)), 6), make_webp(40, 40, halves(40, 40)),
          make_animation(40, {0xff00ff00, 0xffff0000}), make_svg("red")}) {
        for (std::size_t i = 0; i < file.size(); i += 1 + file.size() / 200) {
            static_cast<void>(decode(as_bytes(file.substr(0, i)), icon, {}));
            auto changed = file;
            changed[i] = static_cast<char>(~changed[i]);
            static_cast<void>(decode(as_bytes(changed), icon, {}));
        }
    }
}

} // namespace
} // namespace minnow::image
