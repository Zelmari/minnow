#include "desktop/window_picture.hpp"

#include "base/memory.hpp"

#include <utility>

namespace minnow::desktop {
namespace {

using namespace std::chrono_literals;

// How long it may take to find out which window it is.
constexpr auto patience = 5s;

} // namespace

class WindowPicture::Waiting final : public Effect {
  public:
    explicit Waiting(WindowPicture &owner) : owner_(owner) {}

  private:
    void run() override {
        if (!owner_.desktop_.get<&Window::identifier>(owner_.window_).empty()) {
            owner_.begin();
        }
    }
    WindowPicture &owner_;
};

WindowPicture::WindowPicture(Desktop &desktop, Loop &loop, Window &window)
    : desktop_(desktop), window_(window), timeout_(loop, [this] { finish(nullptr); }) {}

WindowPicture::~WindowPicture() = default;

std::string WindowPicture::name() {
    read(0);
    return picture_ ? picture_->name() : std::string();
}

Result<void> WindowPicture::take(int width, int height) {
    if (!desktop_.supports(Feature::picture)) {
        return failure("This compositor cannot take pictures of windows");
    }
    width_ = width;
    height_ = height;
    running_.reset();
    asked_ = Source::Hold(*this);
    timeout_.start(patience);
    waiting_.clear();
    waiting_.add<Waiting>(*this);
    return {};
}

void WindowPicture::begin() {
    if (running_) {
        return;
    }
    auto started = desktop_.take_picture(
        window_, width_, height_, [this](Result<std::shared_ptr<const Pixels>> pixels) {
            finish(pixels ? Picture::create({.pixels = std::move(*pixels)}) : nullptr);
        });
    if (started) {
        running_ = std::move(*started);
    } else {
        finish(nullptr);
    }
}

void WindowPicture::finish(std::shared_ptr<const Picture> picture) {
    timeout_.stop();
    waiting_.clear();
    if (picture) {
        picture_ = std::move(picture);
        changed(0);
    }
    asked_ = {};
    // This may be what is calling.
    running_.reset();
}

void WindowPicture::stop() noexcept {
    const auto &pixels = picture_ ? picture_->content().pixels : nullptr;
    const auto size = pixels ? pixels->data.size() * sizeof(std::uint32_t) : 0;
    picture_.reset();
    return_memory(size);
}

} // namespace minnow::desktop
