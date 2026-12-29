#include "shell/pictures.hpp"

#include "base/files.hpp"

#include <algorithm>
#include <array>
#include <cstdlib>
#include <utility>

namespace minnow::shell {
namespace {

// The names of pictures from other programs start with this.
constexpr std::string_view from_programs = "memory:";
// A picture can also be an icon, for example of an app whose window has no picture.
constexpr std::string_view icon_prefix = "icon:";

std::string home() {
    const char *folder = std::getenv("HOME");
    return folder ? folder : "";
}

image::Fit fit_of(ui::Fit fit) {
    // Stretching needs all of the picture, and elements do that themselves.
    return fit == ui::Fit::cover ? image::Fit::cover : image::Fit::contain;
}

// The value of a line such as "gtk-icon-theme-name=Papirus" in a section.
std::string setting(const std::string &path, std::string_view section, std::string_view name) {
    const auto text = read_file_in_time(path);
    if (!text) {
        return {};
    }
    std::string_view rest = *text;
    bool inside = false;
    while (!rest.empty()) {
        auto line = rest.substr(0, rest.find('\n'));
        rest.remove_prefix(std::min(line.size() + 1, rest.size()));
        const auto trim = [](std::string_view word) {
            constexpr std::string_view spaces = " \t\r\"";
            const auto begin = std::min(word.find_first_not_of(spaces), word.size());
            const auto end = word.find_last_not_of(spaces);
            return end == std::string_view::npos ? std::string_view{}
                                                 : word.substr(begin, end + 1 - begin);
        };
        line = trim(line);
        if (line.starts_with('[')) {
            inside = line == section;
        } else if (const auto equals = line.find('='); inside && equals != std::string_view::npos &&
                                                       trim(line.substr(0, equals)) == name) {
            return std::string(trim(line.substr(equals + 1)));
        }
    }
    return {};
}

} // namespace

class Pictures::Shown final : public ui::Picture {
  public:
    explicit Shown(std::vector<const Shown *> &all) : all_(all) { all_.push_back(this); }
    ~Shown() override { std::erase(all_, this); }
    Shown(const Shown &) = delete;
    Shown &operator=(const Shown &) = delete;

    const paint::Image *image() const noexcept override { return handle.picture(); }
    paint::Point natural_size() const noexcept override {
        return {static_cast<float>(handle.natural_width()),
                static_cast<float>(handle.natural_height())};
    }
    bool single_color() const noexcept override { return handle.symbolic(); }
    bool lost() const noexcept override {
        return handle.state() == image::State::missing || handle.state() == image::State::failed;
    }

    image::Handle handle;

  private:
    std::vector<const Shown *> &all_;
};

bool Pictures::loading() const noexcept {
    return std::ranges::any_of(
        shown_, [](const auto *shown) { return shown->handle.state() == image::State::loading; });
}

Pictures::Pictures(Loop &loop, image::CacheOptions options,
                   std::function<void(const std::string &)> problem)
    : cache_(loop, std::move(options)), problem_(std::move(problem)) {}

std::unique_ptr<ui::Picture> Pictures::request(const Request &request, ui::Handle element) {
    if (!request.icon && request.source.starts_with(still_prefix)) {
        if (connection_ == nullptr) {
            return nullptr;
        }
        if (windows_ == nullptr) {
            windows_ = std::make_unique<WindowPictures>(
                *connection_, [this](ui::Handle changed) { elements_->picture_changed(changed); },
                problem_);
        }
        return windows_->request(request.source.substr(still_prefix.size()), request, element);
    }
    auto shown = std::make_unique<Shown>(shown_);
    if (!request.icon && request.source.starts_with(icon_prefix)) {
        Request icon = request;
        icon.source.remove_prefix(icon_prefix.size());
        icon.icon = true;
        icon.width = std::min(request.width, request.height);
        // Without a size, it is not known yet how large it has to be.
        if (icon.width > 0) {
            load(*shown, icon, icon.source, element);
        }
        return shown;
    }
    load(*shown, request, request.source, element);
    return shown;
}

void Pictures::set_connection(wayland::Connection &connection) {
    const bool supported = wayland::Capture::supported(connection);
    connection_ = supported ? &connection : nullptr;
    elements_->set_window_pictures(supported);
}

void Pictures::take_window(std::string_view identifier) {
    if (windows_ != nullptr) {
        windows_->take_again(identifier);
    }
}

void Pictures::load(Shown &shown, const Request &request, std::string_view names,
                    ui::Handle element) {
    while (!names.empty()) {
        const auto end = request.icon ? names.find('\n') : std::string_view::npos;
        const auto name = names.substr(0, end);
        names.remove_prefix(end == std::string_view::npos ? names.size() : end + 1);
        if (names.empty()) {
            // Usually there is only one name, and nothing else has to be kept.
            ask(shown, request, name,
                [this, element, source = std::string(name), icon = request.icon, &shown] {
                    complain(source, shown, icon);
                    elements_->picture_changed(element);
                });
            return complain(name, shown, request.icon);
        }
        ask(shown, request, name, [this, element, request, rest = std::string(names), &shown] {
            if (shown.lost()) {
                load(shown, request, rest, element);
            }
            elements_->picture_changed(element);
        });
        if (!shown.lost()) {
            return;
        }
    }
}

void Pictures::ask(Shown &shown, const Request &request, std::string_view name,
                   std::function<void()> changed) {
    std::string source(name);
    if (source.starts_with("~/")) {
        source.replace(0, 1, home());
    } else if (!request.icon && !source.starts_with('/') && !source.starts_with("file:") &&
               !source.starts_with(from_programs)) {
        source.insert(0, folder_ + "/");
    }
    const bool own_size = !request.icon && request.fit == ui::Fit::none;
    // The handle goes with the picture, and its callback goes with the handle.
    shown.handle = cache_.request(
        {
            .source = source,
            .width = own_size ? 0 : request.width,
            .height = own_size ? 0 : request.height,
            .scale = request.scale,
            .fit = request.icon ? image::Fit::icon : fit_of(request.fit),
            .color = request.icon ? std::optional(request.color) : std::nullopt,
        },
        std::move(changed));
}

void Pictures::complain(std::string_view source, const Shown &shown, bool icon) {
    if (!shown.lost()) {
        return;
    }
    const auto state = shown.handle.state();
    // Its program may be gone, which is no mistake in the config.
    if (state == image::State::missing && source.starts_with(from_programs)) {
        return;
    }
    const auto hash = std::hash<std::string_view>{}(source);
    constexpr std::size_t most = 64;
    if (std::ranges::contains(reported_, hash) || reported_.size() == most) {
        return;
    }
    reported_.push_back(hash);
    if (state == image::State::failed) {
        problem_(shown.handle.error());
    } else if (icon) {
        problem_("There is no icon called '" + std::string(source) + "'");
    } else {
        problem_("There is no picture " + std::string(source));
    }
}

std::string icon_theme() {
    const char *config = std::getenv("XDG_CONFIG_HOME");
    const std::string folder = config && *config == '/' ? config : home() + "/.config";
    struct Place {
        const char *file, *section, *name;
    };
    constexpr std::array places{
        Place{"/gtk-4.0/settings.ini", "[Settings]", "gtk-icon-theme-name"},
        Place{"/gtk-3.0/settings.ini", "[Settings]", "gtk-icon-theme-name"},
        Place{"/kdeglobals", "[Icons]", "Theme"},
    };
    for (const auto &[file, section, name] : places) {
        if (auto theme = setting(folder + file, section, name); !theme.empty()) {
            return theme;
        }
    }
    return "Adwaita";
}

} // namespace minnow::shell
