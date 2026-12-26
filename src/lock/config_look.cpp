#include "lock/config_look.hpp"

#include "api/lock_screen.hpp"
#include "script/engine.hpp"
#include "script/types.hpp"
#include "script/window.hpp"

#include <algorithm>
#include <array>
#include <utility>
#include <vector>

namespace minnow::lock {
namespace {

class StatusModule final : public api::LockScreen {
  public:
    explicit StatusModule(const Status &status) : status_(status) {}

    bool checking() override { return status_.checking; }
    std::int64_t typed() override { return static_cast<std::int64_t>(status_.typed); }
    std::optional<std::string> problem() override { return if_any(status_.problem); }
    std::optional<std::string> message() override { return if_any(status_.message); }
    bool caps_lock() override { return status_.caps_lock; }
    std::optional<std::string> layout() override { return if_any(status_.layout); }

    void tell(const Status &before) {
        const auto compare = [&](auto member, Field field) {
            if (before.*member != status_.*member) {
                changed(field);
            }
        };
        compare(&Status::checking, checking_field);
        compare(&Status::typed, typed_field);
        compare(&Status::problem, problem_field);
        compare(&Status::message, message_field);
        compare(&Status::caps_lock, caps_lock_field);
        compare(&Status::layout, layout_field);
    }

  protected:
    void start() override {}
    void stop() noexcept override {}

  private:
    static std::optional<std::string> if_any(const std::string &text) {
        return text.empty() ? std::nullopt : std::optional(text);
    }
    const Status &status_;
};

class ConfigLook final : public Look, public script::WindowHost {
  public:
    ConfigLook(Loop &loop, ConfigLookOptions options)
        : options_(std::move(options)), reactor_(loop), modules_(loop, {.types = types}) {
        modules_.provide(script::LockScreen_type, [this] {
            auto module = std::make_unique<StatusModule>(status_);
            module_ = module.get();
            return module;
        });
    }
    ~ConfigLook() override { engine_.reset(); }
    ConfigLook(const ConfigLook &) = delete;
    ConfigLook &operator=(const ConfigLook &) = delete;

    bool load(ui::Context &context) {
        auto engine = script::Engine::create({
            .folder = options_.folder,
            .modules = &modules_,
            .elements = &context,
            .windows = this,
            .problem = [this](const script::Problem &problem) { report(problem); },
            .log = [this](script::Engine::Level, std::string_view text) { options_.print(text); },
            .memory_limit = std::size_t{32} << 20,
        });
        if (!engine) {
            report({.message = engine.error().message});
            return false;
        }
        engine_ = std::move(*engine);
        if (engine_->run_file(options_.file)) {
            // The windows are added by effects.
            Reactor::run_effects();
            if (window_ == nullptr) {
                report({.file = options_.file,
                        .message = "it describes no lock screen. Use ui.lock_screen { ... }"});
            }
        }
        loaded_ = true;
        return !failed_;
    }

    std::unique_ptr<View> show(ui::Node &root, const wayland::Monitor &monitor) override {
        auto view = std::make_unique<Monitor>(*this);
        if (window_ != nullptr) {
            view->content = window_->fill(root, [&](lua_State *state) {
                lua_createtable(state, 0, 4);
                lua_pushlstring(state, monitor.name.data(), monitor.name.size());
                lua_setfield(state, -2, "name");
                lua_pushinteger(state, monitor.size.width);
                lua_setfield(state, -2, "width");
                lua_pushinteger(state, monitor.size.height);
                lua_setfield(state, -2, "height");
                lua_pushnumber(state, monitor.scale);
                lua_setfield(state, -2, "scale");
                return 1;
            });
        }
        return view;
    }

    void update(const Status &status) override {
        const auto before = std::exchange(status_, status);
        if (module_ != nullptr) {
            module_->tell(before);
        }
    }

    void fill_row(ui::Node &list, std::uint32_t callback, std::size_t index,
                  ui::Node &row) override {
        engine_->elements()->fill_row(list, callback, index, row);
    }

    void added(script::Window &window) override {
        if (window.kind() != script::WindowKind::lock_screen) {
            window.complain("the lock screen shows only ui.lock_screen", {});
        } else if (window_ != nullptr) {
            window.complain("there is already a lock screen. It covers every monitor", {});
        } else {
            window_ = &window;
        }
    }
    void changed(script::Window & /*window*/) override {}
    void removed(script::Window &window) noexcept override {
        if (window_ == &window) {
            window_ = nullptr;
            for (auto *view : views_) {
                view->content.reset();
            }
        }
    }

  private:
    struct Monitor final : public View {
        explicit Monitor(ConfigLook &the_look) : look(the_look) { look.views_.push_back(this); }
        ~Monitor() override { std::erase(look.views_, this); }
        Monitor(const Monitor &) = delete;
        Monitor &operator=(const Monitor &) = delete;
        void pause() override {
            if (content) {
                content->pause();
            }
        }
        void resume() override {
            if (content) {
                content->resume();
                Reactor::run_effects();
            }
        }
        ConfigLook &look;
        std::unique_ptr<script::Content> content;
    };

    void report(const script::Problem &problem) {
        options_.problem(problem);
        if (problem.severity == script::Problem::Severity::error && !std::exchange(failed_, true) &&
            loaded_) {
            options_.broken();
        }
    }

    static constexpr std::array types{&script::Minnow_type, &script::Ui_type, &script::Time_type,
                                      &script::LockScreen_type};

    ConfigLookOptions options_;
    Status status_;
    Reactor reactor_;
    script::Modules modules_;
    StatusModule *module_ = nullptr;
    std::unique_ptr<script::Engine> engine_;
    script::Window *window_ = nullptr;
    std::vector<Monitor *> views_;
    bool loaded_ = false, failed_ = false;
};

} // namespace

std::unique_ptr<Look> config_look(Loop &loop, ui::Context &context, ConfigLookOptions options) {
    auto look = std::make_unique<ConfigLook>(loop, std::move(options));
    return look->load(context) ? std::move(look) : nullptr;
}

} // namespace minnow::lock
