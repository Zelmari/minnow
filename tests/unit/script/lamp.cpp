#include "api/lamp.hpp"

#include <algorithm>

namespace minnow {
namespace {

class DeskLamp final : public api::Lamp {
  public:
    explicit DeskLamp(Loop &loop) : timer_(loop, [this] { answer(); }) {}

    bool available() override { return percent_.has_value(); }
    std::optional<double> percent() override { return percent_; }
    Result<void> set_percent(double value) override {
        if (!percent_) {
            return failure("There is no lamp");
        }
        if (*percent_ != value) {
            percent_ = value;
            changed(percent_field);
        }
        return {};
    }
    api::LampColor color() override { return api::LampColor::warm; }
    Result<void> blink(std::int64_t times) override {
        if (!percent_) {
            return failure("There is no lamp");
        }
        for (std::int64_t i = 0; i < times; ++i) {
            on_switch.emit(false);
            on_switch.emit(true);
        }
        return {};
    }

  protected:
    // A real module would ask over D-Bus or read a file here.
    void start() override { timer_.start({}); }
    void stop() noexcept override {
        timer_.stop();
        percent_.reset();
    }

  private:
    void answer() {
        percent_ = 80;
        changed(available_field);
        changed(percent_field);
    }

    Loop::Timer timer_;
    std::optional<double> percent_;
};

} // namespace

std::unique_ptr<api::Lamp> api::Lamp::create(Loop &loop) {
    return std::make_unique<DeskLamp>(loop);
}

} // namespace minnow
