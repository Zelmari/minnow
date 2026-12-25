#include "image/program/decode.hpp"

#include <array>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <dlfcn.h>
#include <librsvg/rsvg.h>
#include <memory>
#include <string>
#include <string_view>

namespace minnow::image {
namespace {

// librsvg brings about 40 other libraries. Loading it by hand keeps the helper
// quick for everything that is not an SVG file.
// clang-format off
#define MINNOW_SVG_FUNCTIONS(use) \
    use(rsvg_handle_new_from_data) \
    use(rsvg_handle_set_stylesheet) \
    use(rsvg_handle_set_dpi) \
    use(rsvg_handle_get_intrinsic_size_in_pixels) \
    use(rsvg_handle_get_intrinsic_dimensions) \
    use(rsvg_handle_render_document) \
    use(cairo_image_surface_create_for_data) \
    use(cairo_surface_destroy) \
    use(cairo_create) \
    use(cairo_destroy) \
    use(cairo_status) \
    use(g_object_unref) \
    use(g_error_free)
// clang-format on

struct Library {
#define MINNOW_DECLARE(name) decltype(&::name) name = nullptr;
    MINNOW_SVG_FUNCTIONS(MINNOW_DECLARE)
#undef MINNOW_DECLARE

    bool load(void *library) {
        bool complete = true;
#define MINNOW_LOAD(name)                                                                          \
    name = reinterpret_cast<decltype(name)>(dlsym(library, #name));                                \
    complete = complete && name != nullptr;
        MINNOW_SVG_FUNCTIONS(MINNOW_LOAD)
#undef MINNOW_LOAD
        return complete;
    }
};

Library rsvg;
bool loaded = false;

bool usable(double size) {
    return std::isfinite(size) && size > 0;
}

std::unexpected<Error> broken(GError *error) {
    std::string reason = "The SVG file is broken";
    if (error != nullptr) {
        reason += std::string(": ") + error->message;
        rsvg.g_error_free(error);
    }
    return failure(std::move(reason));
}

} // namespace

Result<void> load_svg() {
    if (loaded) {
        return {};
    }
    // Otherwise a single blurred icon starts a thread for each processor.
    setenv("RAYON_NUM_THREADS", "1", 1);
    void *library = dlopen("librsvg-2.so.2", RTLD_LAZY | RTLD_LOCAL);
    if (library == nullptr || !rsvg.load(library)) {
        return failure("SVG files need librsvg, which could not be loaded");
    }
    loaded = true;
    // Whatever the library sets up on first use is then shared by all processes.
    constexpr std::string_view smallest =
        R"(<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 8 8"><path d="M0 0h4v4z"/></svg>)";
    static_cast<void>(decode_svg(std::as_bytes(std::span(smallest)),
                                 {.width = 8, .height = 8, .fit = Fit::icon}, {}));
    return {};
}

Result<Decoded> decode_svg(std::span<const std::byte> file, const Target &target,
                           std::optional<std::uint32_t> color) {
    if (!loaded) {
        return failure("SVG files need librsvg, which could not be loaded");
    }
    GError *error = nullptr;
    // Without an address for the document, librsvg refuses to open other files.
    const std::unique_ptr<RsvgHandle, decltype(rsvg.g_object_unref)> handle(
        rsvg.rsvg_handle_new_from_data(reinterpret_cast<const guint8 *>(file.data()), file.size(),
                                       &error),
        rsvg.g_object_unref);
    if (!handle) {
        return broken(error);
    }
    rsvg.rsvg_handle_set_dpi(handle.get(), 96);

    Decoded result;
    constexpr std::string_view scheme = "ColorScheme-Text";
    const std::string_view text(reinterpret_cast<const char *>(file.data()), file.size());
    result.follows_color = text.contains(scheme);
    if (color && result.follows_color) {
        std::array<char, 64> style{};
        const int size =
            std::snprintf(style.data(), style.size(), ".ColorScheme-Text{color:#%06x !important}",
                          *color & 0xffffff);
        if (rsvg.rsvg_handle_set_stylesheet(handle.get(),
                                            reinterpret_cast<const guint8 *>(style.data()),
                                            static_cast<gsize>(size), &error) == 0) {
            return broken(error);
        }
    }

    double width = 0;
    double height = 0;
    if (rsvg.rsvg_handle_get_intrinsic_size_in_pixels(handle.get(), &width, &height) == 0 ||
        !usable(width) || !usable(height)) {
        gboolean has_width = 0;
        gboolean has_height = 0;
        gboolean has_box = 0;
        RsvgLength ignored_width;
        RsvgLength ignored_height;
        RsvgRectangle box{};
        rsvg.rsvg_handle_get_intrinsic_dimensions(handle.get(), &has_width, &ignored_width,
                                                  &has_height, &ignored_height, &has_box, &box);
        const bool sized = has_box != 0 && usable(box.width) && usable(box.height);
        width = sized ? box.width : 100;
        height = sized ? box.height : 100;
    }
    const auto place = image::place(width, height, true, target);
    result.natural_width = to_pixels(1, static_cast<float>(width));
    result.natural_height = to_pixels(1, static_cast<float>(height));
    auto pixels = Pixels::create(place.width, place.height);
    if (!pixels) {
        return std::unexpected(std::move(pixels.error()));
    }

    const std::unique_ptr<cairo_surface_t, decltype(rsvg.cairo_surface_destroy)> surface(
        rsvg.cairo_image_surface_create_for_data(reinterpret_cast<unsigned char *>(pixels->data()),
                                                 CAIRO_FORMAT_ARGB32, place.width, place.height,
                                                 place.width * 4),
        rsvg.cairo_surface_destroy);
    const std::unique_ptr<cairo_t, decltype(rsvg.cairo_destroy)> cairo(
        rsvg.cairo_create(surface.get()), rsvg.cairo_destroy);
    const RsvgRectangle viewport{
        .x = place.x, .y = place.y, .width = place.picture_width, .height = place.picture_height};
    if (rsvg.rsvg_handle_render_document(handle.get(), cairo.get(), &viewport, &error) == 0) {
        return broken(error);
    }
    if (rsvg.cairo_status(cairo.get()) != CAIRO_STATUS_SUCCESS) {
        return failure("The SVG file could not be drawn");
    }
    result.pixels = std::move(*pixels);
    return result;
}

} // namespace minnow::image
