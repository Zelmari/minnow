#include "shell/window_pictures.hpp"

#include "base/memory.hpp"
#include "ext-foreign-toplevel-list-v1-client.h"
#include "image/raw.hpp"
#include "wayland/capture.hpp"
#include "wayland/protocols.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <utility>

namespace minnow::shell {
namespace {

using wayland::Callback, wayland::Owned;

// Other pictures count from 1, and nothing may take one for the other.
constexpr std::uint64_t first_id = std::uint64_t{1} << 63;

Loop::Duration to_duration(float seconds) {
    return std::chrono::duration_cast<Loop::Duration>(std::chrono::duration<double>(seconds));
}

image::Target target_of(const ui::Pictures::Request &request) {
    const bool own_size = request.fit == ui::Fit::none;
    return {.width = own_size ? 0 : image::to_pixels(request.width, request.scale),
            .height = own_size ? 0 : image::to_pixels(request.height, request.scale),
            // Stretching needs all of the picture, and elements do that themselves.
            .fit = request.fit == ui::Fit::cover ? image::Fit::cover : image::Fit::contain,
            .scale = request.scale};
}

} // namespace

// The windows that can be shown. It must not be destroyed while the compositor may still
// send a new window, or libwayland gives up the connection. So it outlives its owner a
// little.
struct WindowPictures::List {
    struct Toplevel {
        List &list;
        Owned<ext_foreign_toplevel_handle_v1> object;
        std::string identifier{};
    };
    WindowPictures *owner; // null when it is over
    Owned<ext_foreign_toplevel_list_v1> object;
    std::vector<std::unique_ptr<Toplevel>> toplevels{};
    bool complete = false;

    ext_foreign_toplevel_handle_v1 *find(std::string_view identifier) const noexcept {
        const auto found = std::ranges::find(toplevels, identifier, &Toplevel::identifier);
        return found != toplevels.end() ? (*found)->object.get() : nullptr;
    }

    static void added(List &self, ext_foreign_toplevel_handle_v1 *object) {
        Owned<ext_foreign_toplevel_handle_v1> owned(object);
        if (self.owner != nullptr) {
            auto &toplevel =
                *self.toplevels.emplace_back(std::make_unique<Toplevel>(self, std::move(owned)));
            ext_foreign_toplevel_handle_v1_add_listener(object, &toplevel_events, &toplevel);
        }
    }
    static void named(Toplevel &toplevel, const char *text) {
        toplevel.identifier = text;
        if (toplevel.list.owner != nullptr && toplevel.list.complete) {
            // An element may have asked for it a moment ago.
            toplevel.list.owner->take_again(toplevel.identifier);
        }
    }
    static void closed(Toplevel &toplevel);

    static constexpr ext_foreign_toplevel_list_v1_listener events{
        .toplevel = Callback<added>::call,
        .finished = wayland::ignore,
    };
    static constexpr ext_foreign_toplevel_handle_v1_listener toplevel_events{
        .closed = Callback<closed>::call,
        .done = wayland::ignore,
        .title = wayland::ignore,
        .app_id = wayland::ignore,
        .identifier = Callback<named>::call,
    };
};

struct WindowPictures::Small {
    Small(WindowPictures &the_owner, image::Pixels the_pixels, wayland::Size of)
        : owner(the_owner), pixels(std::move(the_pixels)), image{.pixels = pixels.data(),
                                                                 .width = pixels.width(),
                                                                 .height = pixels.height(),
                                                                 .stride = pixels.width(),
                                                                 .id = first_id + ++owner.last_id_},
          window(of) {
        owner.bytes_ += pixels.bytes();
    }
    ~Small() {
        owner.bytes_ -= pixels.bytes();
        owner.freed_ += pixels.bytes();
        owner.tidy_.start({}); // many often go together
    }
    Small(const Small &) = delete;
    Small &operator=(const Small &) = delete;

    WindowPictures &owner;
    image::Pixels pixels;
    paint::Image image;
    wayland::Size window; // how large that was
};

class WindowPictures::Shown final : public ui::Picture {
  public:
    Shown(WindowPictures &owner, Window &window, const ui::Pictures::Request &request,
          ui::Handle element)
        : window(window), element(element), target(target_of(request)),
          refresh_every(request.refresh_every), owner_(owner) {}
    ~Shown() override { owner_.forget(*this); }
    Shown(const Shown &) = delete;
    Shown &operator=(const Shown &) = delete;

    // Only somebody who draws it asks for it.
    const paint::Image *image() const noexcept override {
        if (small == nullptr) {
            return nullptr;
        }
        if (!std::exchange(seen, true) && refresh_every > 0) {
            owner_.plan();
        }
        return &small->image;
    }
    paint::Point natural_size() const noexcept override {
        return small != nullptr
                   ? paint::Point{static_cast<float>(small->window.width) / target.scale,
                                  static_cast<float>(small->window.height) / target.scale}
                   : paint::Point{};
    }
    bool single_color() const noexcept override { return false; }
    bool lost() const noexcept override { return is_lost; }

    bool same_target(const Shown &other) const noexcept {
        return target.width == other.target.width && target.height == other.target.height &&
               target.fit == other.target.fit;
    }

    Window &window;
    ui::Handle element;
    image::Target target;
    float refresh_every;
    std::shared_ptr<const Small> small;
    bool is_lost = false;
    mutable bool seen = false; // since the last picture was taken

  private:
    WindowPictures &owner_;
};

struct WindowPictures::Window {
    Window(WindowPictures &owner, std::string name)
        : identifier(std::move(name)), patience(owner.connection_.loop(), [this, &owner] {
              owner.give_up(*this, "It did not answer within 'patience' of window_pictures");
          }) {}
    std::string identifier;
    std::vector<Shown *> users;
    bool wanted = false;
    std::unique_ptr<wayland::Capture> capture;
    std::size_t buffer = 0; // the bytes of the whole window while it is taken
    Loop::Timer patience;
    std::optional<Loop::Clock::time_point> asked; // the last time
    std::string problem;                          // the last one that was logged
};

void WindowPictures::List::closed(Toplevel &toplevel) {
    List &list = toplevel.list;
    const std::string identifier = std::move(toplevel.identifier);
    std::erase_if(list.toplevels, [&](const auto &one) { return one.get() == &toplevel; });
    if (list.owner == nullptr) {
        return;
    }
    if (Window *window = list.owner->find(identifier)) {
        for (Shown *shown : window->users) {
            shown->small.reset();
        }
        list.owner->give_up(*window);
    }
}

WindowPictures::WindowPictures(wayland::Connection &connection,
                               std::function<void(ui::Handle)> changed,
                               std::function<void(const std::string &)> problem)
    : connection_(connection), changed_(std::move(changed)), problem_(std::move(problem)),
      soon_(connection.loop(), [this] { go_on(); }),
      again_(connection.loop(), [this] { plan(planned_); }),
      tidy_(connection.loop(), [this] { return_memory(std::exchange(freed_, 0)); }) {}

WindowPictures::~WindowPictures() {
    stop_list();
}

WindowPictures::Window *WindowPictures::find(std::string_view identifier) const noexcept {
    const auto found = std::ranges::find(windows_, identifier, &Window::identifier);
    return found != windows_.end() ? found->get() : nullptr;
}

std::unique_ptr<ui::Picture> WindowPictures::request(std::string_view identifier,
                                                     const ui::Pictures::Request &request,
                                                     ui::Handle element) {
    if (request.window_pictures != nullptr) {
        settings_ = *request.window_pictures;
    }
    Window *window = find(identifier);
    if (window == nullptr) {
        window =
            windows_.emplace_back(std::make_unique<Window>(*this, std::string(identifier))).get();
    }
    auto shown = std::make_unique<Shown>(*this, *window, request, element);
    // Whatever changes its size asks again and again. That needs no new picture of the
    // window as long as there is one that is large enough.
    bool enough = false;
    for (const Shown *other : window->users) {
        if (other->small == nullptr) {
            continue;
        }
        const auto &small = *other->small;
        const auto fits =
            image::place(small.window.width, small.window.height, false, shown->target);
        const bool same_part =
            shown->target.fit == image::Fit::contain && other->target.fit == image::Fit::contain;
        const bool larger =
            small.image.width + 1 >= fits.width && small.image.height + 1 >= fits.height;
        if (other->same_target(*shown) || (same_part && larger)) {
            shown->small = other->small;
            enough = true;
            break;
        }
        if (same_part) {
            shown->small = other->small; // until there is a better one
        }
    }
    window->users.push_back(shown.get());
    if (!enough && window->capture == nullptr) {
        window->wanted = true;
        soon_.start({});
    }
    plan();
    return shown;
}

void WindowPictures::take_again(std::string_view identifier) {
    if (Window *window = find(identifier)) {
        window->wanted = true;
        soon_.start({});
    }
}

void WindowPictures::forget(Shown &shown) noexcept {
    Window &window = shown.window;
    std::erase(window.users, &shown);
    if (!window.users.empty()) {
        return;
    }
    in_flight_ -= window.buffer;
    std::erase_if(windows_, [&](const auto &one) { return one.get() == &window; });
    // Others may have waited for its turn.
    soon_.start({});
}

// Gives the next windows their turn.
void WindowPictures::go_on() {
    if (windows_.empty()) {
        again_.stop();
        stop_list();
        return;
    }
    // Those that wait for memory come first, one at a time, because each may end others.
    Window *waiting = nullptr;
    for (const auto &one : windows_) {
        if (one->capture != nullptr && one->capture->waiting() > 0 &&
            (waiting == nullptr || one->asked < waiting->asked)) {
            waiting = one.get();
        }
    }
    if (waiting != nullptr) {
        if (fits(*waiting, waiting->capture->waiting())) {
            waiting->patience.start(to_duration(settings_.patience));
            soon_.start({});
            waiting->capture->go_on(); // afterwards, the window may be gone
        }
        return;
    }
    if (std::ranges::none_of(windows_, [](const auto &one) { return one->wanted; })) {
        return;
    }
    if (list_ == nullptr) {
        list_ = std::make_shared<List>(this, Owned<ext_foreign_toplevel_list_v1>(
                                                 connection_.bind<ext_foreign_toplevel_list_v1>(
                                                     ext_foreign_toplevel_list_v1_interface, 1)));
        if (list_->object == nullptr) {
            list_->complete = true;
        } else {
            ext_foreign_toplevel_list_v1_add_listener(list_->object.get(), &List::events,
                                                      list_.get());
            // By then, all windows have been named.
            connection_.after_sync([list = list_] {
                list->complete = true;
                if (list->owner != nullptr) {
                    list->owner->soon_.start({});
                }
            });
        }
    }
    if (!list_->complete) {
        return;
    }
    auto running =
        std::ranges::count_if(windows_, [](const auto &one) { return one->capture != nullptr; });
    while (static_cast<float>(running) < std::floor(settings_.at_once)) {
        // Whoever has waited longest. Never comes before any time.
        Window *next = nullptr;
        for (const auto &one : windows_) {
            if (one->wanted && one->capture == nullptr &&
                (next == nullptr || one->asked < next->asked)) {
                next = one.get();
            }
        }
        if (next == nullptr) {
            return;
        }
        running += start(*next) ? 1 : 0;
    }
}

// If it returns false, the window may be gone.
bool WindowPictures::start(Window &window) {
    window.wanted = false;
    window.asked = Loop::Clock::now();
    auto *toplevel = list_->find(window.identifier);
    if (toplevel == nullptr) {
        give_up(window);
        return false;
    }
    auto capture = wayland::Capture::window(
        connection_, toplevel,
        [this, &window](const Result<wayland::Capture::Image> &image) {
            if (!image) {
                give_up(window, image.error().code == wayland::Capture::gone
                                    ? std::string_view{}
                                    : std::string_view{image.error().message});
            } else if (image->transform != WL_OUTPUT_TRANSFORM_NORMAL) {
                give_up(window, "The compositor sent it turned");
            } else {
                finish(window, *image);
            }
        },
        [this, &window](std::size_t bytes) { return allow(window, bytes); });
    if (!capture) {
        give_up(window, capture.error().message);
        return false;
    }
    window.capture = std::move(*capture);
    window.patience.start(to_duration(settings_.patience));
    return true;
}

// The whole window counts until it is made small, except that one may always be taken.
bool WindowPictures::fits(const Window &window, std::size_t bytes) const noexcept {
    const std::size_t others = in_flight_ - window.buffer;
    const auto most = static_cast<double>(settings_.memory) * (1 << 20);
    return others == 0 || static_cast<double>(bytes_ + others + bytes) <= most;
}

bool WindowPictures::allow(Window &window, std::size_t bytes) {
    if (!fits(window, bytes)) {
        window.patience.stop(); // it is not the window that is slow
        return false;
    }
    in_flight_ += bytes - window.buffer;
    window.buffer = bytes;
    return true;
}

void WindowPictures::finish(Window &window, const wayland::Capture::Image &image) {
    using enum image::Order;
    const auto order = image.swapped ? (image.opaque ? xbgr : abgr) : (image.opaque ? xrgb : argb);
    window.problem.clear();
    const auto most = static_cast<double>(settings_.memory) * (1 << 20);
    for (Shown *shown : window.users) {
        shown->small.reset();
        shown->is_lost = shown->seen = false;
    }
    for (std::size_t i = 0; i < window.users.size(); ++i) {
        Shown &shown = *window.users[i];
        const auto same = std::ranges::find_if(
            window.users.begin(), window.users.begin() + static_cast<std::ptrdiff_t>(i),
            [&](const Shown *other) { return other->same_target(shown); });
        if (*same != &shown) {
            shown.small = (*same)->small;
            shown.is_lost = (*same)->is_lost;
            continue;
        }
        const auto size = image::place(image.size.width, image.size.height, false, shown.target);
        if (static_cast<double>(bytes_) + 4.0 * size.width * size.height > most) {
            shown.is_lost = true;
            if (!std::exchange(reported_, true)) {
                problem_("Pictures of windows need more memory than 'memory' of "
                         "window_pictures in ui.defaults allows, so some are left out");
            }
            continue;
        }
        auto pixels = image::from_pixels(image.pixels, image.size.width, image.size.height, order,
                                         shown.target);
        if (pixels) {
            shown.small = std::make_shared<Small>(*this, std::move(*pixels), image.size);
        } else {
            shown.is_lost = true;
        }
    }
    std::vector<ui::Handle> elements;
    for (const Shown *shown : window.users) {
        elements.push_back(shown->element);
    }
    done(window);
    tell(elements);
}

// What was there before stays. Without a reason, nothing went wrong, as when the
// window closed.
void WindowPictures::give_up(Window &window, std::string_view why) {
    if (!why.empty() && why != window.problem) {
        window.problem = why;
        problem_("No picture of window " + window.identifier + ". " + window.problem);
    }
    std::vector<ui::Handle> elements;
    for (Shown *shown : window.users) {
        const bool lost = shown->small == nullptr;
        // Drawing it again shows that somebody still looks.
        const bool ask = !lost && shown->refresh_every > 0 && std::exchange(shown->seen, false);
        if (std::exchange(shown->is_lost, lost) != lost || ask) {
            elements.push_back(shown->element);
        }
    }
    done(window);
    tell(elements);
}

void WindowPictures::done(Window &window) {
    window.patience.stop();
    in_flight_ -= std::exchange(window.buffer, 0);
    window.capture.reset(); // which may be what is calling
    plan();
    soon_.start({});
}

// Afterwards the window may be gone, because nobody shows it any more.
void WindowPictures::tell(const std::vector<ui::Handle> &elements) {
    for (const ui::Handle element : elements) {
        changed_(element);
    }
}

// Finds out which windows need another picture by now, and when the next one does. While
// nobody draws the last one, such as behind a lock screen, there is no need for another.
void WindowPictures::plan(Loop::Clock::time_point reached) {
    // The timer is never early, but tests make it come sooner.
    const auto now = std::max(Loop::Clock::now(), reached);
    std::optional<Loop::Clock::time_point> next;
    for (const auto &window : windows_) {
        float every = 0;
        for (const Shown *shown : window->users) {
            if (shown->refresh_every > 0 && (shown->seen || shown->is_lost)) {
                every = every > 0 ? std::min(every, shown->refresh_every) : shown->refresh_every;
            }
        }
        if (every <= 0 || window->wanted || window->capture != nullptr || !window->asked) {
            continue;
        }
        const auto due = *window->asked + to_duration(every);
        if (due <= now) {
            window->wanted = true;
            soon_.start({});
        } else {
            next = next ? std::min(*next, due) : due;
        }
    }
    if (next) {
        planned_ = *next;
        again_.start(*next - now);
    } else {
        again_.stop();
    }
}

void WindowPictures::stop_list() {
    if (list_ == nullptr) {
        return;
    }
    list_->owner = nullptr;
    list_->toplevels.clear();
    if (list_->object != nullptr) {
        ext_foreign_toplevel_list_v1_stop(list_->object.get());
    }
    connection_.after_sync([list = std::move(list_)] {});
}

} // namespace minnow::shell
