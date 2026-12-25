#include "paint/raster.hpp"
#include "pictures/scenes.hpp"
#include "support/cairo_canvas.hpp"
#include "support/picture.hpp"

#include <gtest/gtest.h>
#include <string>

namespace minnow::paint {
namespace {

using test::Picture;
using test::Scene;

Picture draw(const Scene &scene, const Kernels &kernels = best_kernels()) {
    Picture picture(scene.width, scene.height);
    Raster raster(kernels);
    raster.begin({picture.pixels.data(), picture.width, picture.height, picture.width});
    scene.draw(raster);
    raster.end();
    return picture;
}

class Pictures : public testing::TestWithParam<Scene> {};

TEST_P(Pictures, LookAsAccepted) {
    EXPECT_TRUE(test::matches_picture(std::string("paint/") + GetParam().name, draw(GetParam())));
}

TEST_P(Pictures, LookAlikeWithCairo) {
    const Picture ours = draw(GetParam());
    Picture cairos(ours.width, ours.height);
    {
        test::CairoCanvas canvas(cairos);
        GetParam().draw(canvas);
    }
    // A few pixels at the ends of very thin shapes may be further apart.
    EXPECT_TRUE(test::same_picture(std::string("cairo/") + GetParam().name, ours, cairos, {8, 10}));
    EXPECT_LE(test::difference(ours, cairos).largest, 20);
}

TEST_P(Pictures, AreTheSameOnAllProcessors) {
    const Picture portable = draw(GetParam(), kernels_portable());
    EXPECT_TRUE(portable.pixels == draw(GetParam(), kernels_baseline()).pixels);
    EXPECT_TRUE(portable.pixels == draw(GetParam(), best_kernels()).pixels);
}

INSTANTIATE_TEST_SUITE_P(Scenes, Pictures,
                         testing::ValuesIn(test::scenes().begin(), test::scenes().end()),
                         [](const auto &info) {
                             std::string name = info.param.name;
                             std::erase(name, '-');
                             return name;
                         });

} // namespace
} // namespace minnow::paint
