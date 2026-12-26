#include "lock/look.hpp"

#include <algorithm>
#include <array>
#include <chrono>
#include <cstdio>
#include <ctime>
#include <string>
#include <vector>

namespace minnow::lock {
namespace {

using ui::Prop;
using ui::Type;
using ui::Value;

constexpr paint::Color background{16, 18, 24};
constexpr paint::Color text{236, 239, 244};
constexpr paint::Color faint{236, 239, 244, 150};
constexpr paint::Color wrong{255, 128, 120};
constexpr paint::Color warning{255, 200, 90};

std::string time_now() {
    const std::time_t now = std::time(nullptr);
    std::tm local{};
    localtime_r(&now, &local);
    std::array<char, 16> result{};
    std::snprintf(result.data(), result.size(), "%02d:%02d", local.tm_hour, local.tm_min);
    return result.data();
}

ui::Node &add(ui::Node &parent, Type type) {
    return *parent.append(parent.context().create(type));
}

ui::Node &add_line(ui::Node &parent, float size, paint::Color color) {
    auto &line = add(parent, Type::text);
    line.set(Prop::size, Value::number(size));
    line.set(Prop::color, Value::color(color));
    line.set(Prop::text_align, Value::choice(ui::TextAlign::center));
    line.set(Prop::wrap, Value::boolean(true));
    return line;
}

void write(ui::Node &line, std::string_view words) {
    line.set(Prop::text, Value::text(words));
    line.set(Prop::visible, Value::boolean(!words.empty()));
}

class BuiltIn final : public Look {
    class Monitor final : public View {
      public:
        Monitor(BuiltIn &look, ui::Node &root)
            : look_(look), clock_(add_line(root, 84, text)), entry_(add(root, Type::entry)),
              keyboard_(add(root, Type::row)), caps_lock_(add_line(keyboard_, 14, warning)),
              layout_(add_line(keyboard_, 14, faint)), below_(add(root, Type::column)),
              problem_(add_line(below_, 16, wrong)), message_(add_line(below_, 16, text)) {
            root.set(Prop::background, Value::color(background));
            root.set(Prop::align, Value::choice(ui::Align::center));
            root.set(Prop::justify, Value::choice(ui::Justify::center));
            root.set(Prop::gap, Value::number(16));
            root.set(Prop::padding, Value::number(24));
            clock_.set(Prop::weight, Value::number(300));
            entry_.set(Prop::width, Value::number(320));
            entry_.set(Prop::padding, Value::edges({12, 16, 12, 16}));
            entry_.set(Prop::size, Value::number(16));
            entry_.set(Prop::radius, Value::number(12));
            entry_.set(Prop::background, Value::color({255, 255, 255, 18}));
            entry_.set(Prop::border_width, Value::number(1));
            entry_.set(Prop::password, Value::boolean(true));
            keyboard_.set(Prop::gap, Value::number(12));
            caps_lock_.set(Prop::text, Value::text("Caps Lock is on"));
            // As high as a few lines, so that nothing jumps when they appear.
            below_.set(Prop::align, Value::choice(ui::Align::center));
            below_.set(Prop::gap, Value::number(6));
            below_.set(Prop::width, Value::number(480));
            below_.set(Prop::height, Value::number(120));
            tick();
            look_.monitors_.push_back(this);
        }
        ~Monitor() override { std::erase(look_.monitors_, this); }
        Monitor(const Monitor &) = delete;
        Monitor &operator=(const Monitor &) = delete;

        void update(const Status &status) override {
            entry_.set(Prop::placeholder, Value::text(status.checking ? "Checking…" : "Password"));
            entry_.set(
                Prop::border_color,
                Value::color(status.problem.empty() ? paint::Color{255, 255, 255, 60} : wrong));
            caps_lock_.set(Prop::visible, Value::boolean(status.caps_lock));
            write(layout_, status.layout);
            write(problem_, status.problem);
            write(message_, status.message);
        }
        void tick() { clock_.set(Prop::text, Value::text(time_now())); }

      private:
        BuiltIn &look_;
        ui::Node &clock_, &entry_, &keyboard_, &caps_lock_, &layout_, &below_, &problem_, &message_;
    };

  public:
    explicit BuiltIn(Loop &loop) {
        if (auto clock = WallTimer::create(loop, [this](bool) { tick(); })) {
            clock_ = std::move(*clock);
        }
    }

    std::unique_ptr<View> show(ui::Node &root, const wayland::Monitor &) override {
        return std::make_unique<Monitor>(*this, root);
    }

    // Frames stop while the monitors are off, and then the clock stops as well.
    void before_frame() override {
        for (auto *monitor : monitors_) {
            monitor->tick();
        }
        if (clock_ && !running_) {
            const auto now = std::chrono::system_clock::now();
            running_ =
                clock_
                    ->start(std::chrono::floor<std::chrono::minutes>(now) + std::chrono::minutes(1))
                    .has_value();
        }
    }

  private:
    void tick() {
        running_ = false;
        for (auto *monitor : monitors_) {
            monitor->tick();
        }
    }

    std::unique_ptr<WallTimer> clock_;
    std::vector<Monitor *> monitors_;
    bool running_ = false;
};

} // namespace

std::unique_ptr<Look> built_in_look(Loop &loop) {
    return std::make_unique<BuiltIn>(loop);
}

} // namespace minnow::lock
