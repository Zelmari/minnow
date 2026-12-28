#include "api/brightness.hpp"
#include "service/brightness.hpp"
#include "service/log_problem.hpp"
#include "service/module.hpp"

namespace minnow {
namespace {

class BrightnessModule final : OnBus, public api::Brightness {
  public:
    explicit BrightnessModule(Loop &loop)
        : OnBus{Bus::shared(loop, Bus::Kind::system)}, lights_(loop, *bus) {
        lights_.on_problem = log_problem;
    }

    bool available() override { return lights_.monitor().has_value(); }
    std::optional<double> percent() override { return lights_.monitor(); }
    Result<void> set_percent(double value) override { return lights_.set_monitor(value); }
    std::optional<double> keyboard_percent() override { return lights_.keyboard(); }
    Result<void> set_keyboard_percent(double value) override { return lights_.set_keyboard(value); }
    Result<void> change(double percent) override { return lights_.change_monitor(percent); }
    Result<void> change_keyboard(double percent) override {
        return lights_.change_keyboard(percent);
    }

  protected:
    void start() override {}
    void stop() noexcept override {}

  private:
    minnow::Brightness lights_;
};

} // namespace

std::unique_ptr<api::Brightness> api::Brightness::create(Loop &loop) {
    return std::make_unique<BrightnessModule>(loop);
}

} // namespace minnow
