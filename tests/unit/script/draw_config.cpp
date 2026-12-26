// Draws every window of a config into a PNG, with sample values and without a
// screen, to look at what the docs and other configs really give:
//
//   draw-config FOLDER/init.lua PICTURES
#include "base/loop.hpp"
#include "paint/raster.hpp"
#include "script/element.hpp"
#include "script/types.hpp"
#include "script/window.hpp"
#include "support/picture.hpp"
#include "text/text.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <exception>
#include <filesystem>
#include <memory>
#include <span>
#include <string>
#include <utility>
#include <vector>

namespace minnow::script {
namespace {

using namespace std::chrono_literals;

// A ring in place of every icon and picture.
class Rings final : public ui::Pictures {
    class Ring final : public ui::Picture {
      public:
        Ring(int width, int height) {
            image_.width = image_.stride = width;
            image_.height = height;
            const float middle_x = static_cast<float>(width) / 2;
            const float middle_y = static_cast<float>(height) / 2;
            for (int y = 0; y < height; ++y) {
                for (int x = 0; x < width; ++x) {
                    const float from = std::hypot((static_cast<float>(x) + 0.5F) / middle_x - 1,
                                                  (static_cast<float>(y) + 0.5F) / middle_y - 1);
                    pixels_.push_back(from < 0.9F && from > 0.6F ? 0xFF000000U : 0);
                }
            }
            image_.pixels = pixels_.data();
            image_.id = 1;
        }
        const paint::Image *image() const noexcept override { return &image_; }
        paint::Point natural_size() const noexcept override {
            return {static_cast<float>(image_.width), static_cast<float>(image_.height)};
        }
        bool single_color() const noexcept override { return true; }

      private:
        std::vector<std::uint32_t> pixels_;
        paint::Image image_{};
    };

  public:
    std::unique_ptr<ui::Picture> request(const Request &request, ui::Handle /*node*/) override {
        const auto side = [&](int size) {
            const float real = static_cast<float>(size == 0 ? 64 : size) * request.scale;
            return std::clamp(static_cast<int>(std::lround(real)), 1, 2000);
        };
        return std::make_unique<Ring>(side(request.width), side(request.height));
    }
};

class Artist final : public WindowHost, public ui::Host {
  public:
    Artist(Modules &modules, text::Engine &text, const std::filesystem::path &file)
        : context_(text, &rings_) {
        auto engine = Engine::create({
            .folder = file.parent_path().string(),
            .modules = &modules,
            .elements = &context_,
            .windows = this,
            .simulate = true,
            .problem =
                [this](const Problem &problem) {
                    std::fprintf(stderr, "%s:%d: %s\n", problem.file.c_str(), problem.line,
                                 problem.message.c_str());
                    failed = true;
                },
            .log =
                [](Engine::Level, std::string_view line) {
                    std::printf("%.*s\n", static_cast<int>(line.size()), line.data());
                },
        });
        if (!engine) {
            std::fprintf(stderr, "%s\n", engine.error().message.c_str());
            failed = true;
            return;
        }
        engine_ = std::move(*engine);
        engine_->run_file(file.filename().string());
        Reactor::run_effects();
    }
    ~Artist() override {
        engine_.reset();
        Reactor::run_effects();
    }
    Artist(const Artist &) = delete;
    Artist &operator=(const Artist &) = delete;

    void draw(const std::string &folder) {
        for (std::size_t i = 0; i < windows_.size(); ++i) {
            draw(*windows_[i], folder);
        }
    }

    void added(Window &window) override { windows_.push_back(&window); }
    void changed(Window & /*window*/) override {}
    void removed(Window &window) noexcept override { std::erase(windows_, &window); }

    void request_frame() override {}
    void wake_at(std::optional<ui::Time> /*time*/) override {}
    bool handle(ui::Node & /*node*/, std::uint32_t /*callback*/,
                const ui::Event & /*event*/) override {
        return true;
    }
    void fill_row(ui::Node &list, std::uint32_t callback, std::size_t index,
                  ui::Node &row) override {
        engine_->elements()->fill_row(list, callback, index, row);
    }

    bool failed = false;

  private:
    // The size that the options ask for. 0 is as large as the content.
    static paint::Point wanted_size(const Window &window) {
        constexpr float monitor_width = 1280, monitor_height = 720;
        const auto side = [](const auto &size, float whole) {
            return !size ? 0.F : size->fill ? whole : static_cast<float>(size->pixels);
        };
        if (const auto *bar = std::get_if<api::BarOptions>(&window.options())) {
            const bool level =
                bar->position == api::BarPosition::top || bar->position == api::BarPosition::bottom;
            return {level ? monitor_width : static_cast<float>(bar->width.value_or(0)),
                    level ? static_cast<float>(bar->height.value_or(0)) : monitor_height};
        }
        if (const auto *panel = std::get_if<api::PanelOptions>(&window.options())) {
            return {side(panel->width, monitor_width), side(panel->height, monitor_height)};
        }
        return std::visit(
            [](const auto &options) -> paint::Point {
                if constexpr (requires { static_cast<float>(options.width.value_or(0)); }) {
                    return {static_cast<float>(options.width.value_or(0)),
                            static_cast<float>(options.height.value_or(0))};
                } else {
                    return {};
                }
            },
            window.options());
    }

    void draw(Window &window, const std::string &folder) {
        ui::Tree tree(context_, *this);
        const auto content = window.fill(tree.root(), [](lua_State *state) {
            lua_createtable(state, 0, 1);
            push(state, std::string_view("DP-1"));
            lua_setfield(state, -2, "name");
            return 1;
        });
        Reactor::run_effects();
        constexpr float scale = 2;
        auto size = wanted_size(window);
        const auto natural = tree.content_size(size.x, size.y);
        size = {size.x > 0 ? size.x : std::max(natural.x, 1.F),
                size.y > 0 ? size.y : std::max(natural.y, 1.F)};
        const auto pixels = [](float side) {
            return std::clamp(static_cast<int>(std::ceil(side * scale)), 1, 8000);
        };
        test::Picture picture(pixels(size.x), pixels(size.y));
        tree.resize(picture.width, picture.height, scale);
        tree.show();
        // Animations have ended, and rows of lists exist.
        for (auto now = ui::Time() + 1000s; now < ui::Time() + 1005s; now += 100ms) {
            tree.update(now);
            Reactor::run_effects();
        }
        // On grey, as many windows have no background.
        test::Picture whole(picture.width, picture.height, 0xFF606068);
        const paint::Area all{0, 0, picture.width, picture.height};
        paint::Raster raster;
        raster.begin({picture.pixels.data(), picture.width, picture.height, picture.width},
                     {&all, 1});
        tree.paint(raster, {&all, 1});
        raster.end();
        for (std::size_t i = 0; i < whole.pixels.size(); ++i) {
            const auto front = picture.pixels[i];
            std::uint32_t mixed = 0;
            for (unsigned shift = 0; shift < 32; shift += 8) {
                const auto back = whole.pixels[i] >> shift & 0xFFU;
                mixed |= ((front >> shift & 0xFFU) + back * (255 - (front >> 24U)) / 255) << shift;
            }
            whole.pixels[i] = mixed;
        }
        const auto path = folder + "/" + window.id() + ".png";
        if (const auto written = test::write_png(path, whole); !written) {
            std::fprintf(stderr, "%s\n", written.error().message.c_str());
            failed = true;
        }
        std::printf("%s: %g x %g\n", path.c_str(), static_cast<double>(size.x),
                    static_cast<double>(size.y));
    }

    Rings rings_;
    ui::Context context_;
    std::unique_ptr<Engine> engine_;
    std::vector<Window *> windows_;
};

int draw_config(const char *file, const char *folder) {
    const auto loop = Loop::create();
    const auto text = text::Engine::create();
    if (!loop || !text) {
        std::fputs("could not start\n", stderr);
        return 1;
    }
    const Reactor reactor(**loop);
    Modules modules(**loop);
    Artist artist(modules, **text, std::filesystem::absolute(file));
    artist.draw(folder);
    return artist.failed ? 1 : 0;
}

} // namespace
} // namespace minnow::script

int main(int argc, char **argv) {
    if (argc != 3) {
        std::fputs("Usage: draw-config FOLDER/init.lua PICTURES\n", stderr);
        return 2;
    }
    try {
        return minnow::script::draw_config(argv[1], argv[2]);
    } catch (const std::exception &error) {
        std::fprintf(stderr, "%s\n", error.what());
        return 1;
    }
}
