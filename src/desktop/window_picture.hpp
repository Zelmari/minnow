#pragma once

#include "base/picture.hpp"
#include "desktop/desktop.hpp"

#include <memory>
#include <string>

namespace minnow::desktop {

// How a window looked when somebody asked last. It is a still picture, made
// small at once. A few seconds after nothing reads it any more, it is freed.
class WindowPicture final : public Service {
  public:
    // The window and the desktop must outlive it.
    WindowPicture(Desktop &desktop, Loop &loop, Window &window);
    ~WindowPicture() override;

    // Its name for ui.image, or empty. In an effect, this also remembers that
    // the name was read.
    std::string name();
    // Takes a new one that fits into this size, in logical pixels. A size of 0
    // leaves that side free. The former one stays until then.
    Result<void> take(int width, int height);

  private:
    class Waiting;
    void start() override {}
    void stop() noexcept override;
    void begin();
    void finish(std::shared_ptr<const Picture> picture);

    Desktop &desktop_;
    Window &window_;
    std::shared_ptr<const Picture> picture_;
    int width_ = 0, height_ = 0;
    // The window can only be captured once its identifier is known.
    Scope waiting_;
    std::shared_ptr<void> running_;
    // Keeps the picture until somebody has had the time to read it.
    Source::Hold asked_;
    Loop::Timer timeout_;
};

} // namespace minnow::desktop
