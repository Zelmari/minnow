#include "api/apps.hpp"
#include "service/apps.hpp"
#include "service/log_problem.hpp"

namespace minnow {
namespace {

api::App convert(const minnow::App &app) {
    api::App result{.id = app.id,
                    .name = app.name,
                    .description = app.description,
                    .icon = app.icon,
                    .actions = {}};
    for (const auto &action : app.actions) {
        result.actions.push_back({.id = action.id, .name = action.name, .icon = action.icon});
    }
    return result;
}

class AppsModule final : public api::Apps {
  public:
    explicit AppsModule(Loop &loop) : commands_(loop), apps_(loop, commands_) {
        apps_.on_problem = log_problem;
    }

    std::vector<api::App> all() override {
        std::vector<api::App> result;
        for (const auto &app : apps_.all()) {
            result.push_back(convert(app));
        }
        return result;
    }
    std::vector<api::App> search(std::string_view text, std::int64_t most) override {
        std::vector<api::App> result;
        for (const auto *app : apps_.search(text, static_cast<std::size_t>(most))) {
            result.push_back(convert(*app));
        }
        return result;
    }
    std::optional<api::App> find(std::string_view id) override {
        const auto app = apps_.find(id);
        return app ? std::optional(convert(*app)) : std::nullopt;
    }
    Result<void> launch(const api::AppsLaunchOptions &options) override {
        return apps_.launch(options.id,
                            {.action = options.action.value_or(""),
                             .targets = options.open.value_or(std::vector<std::string>()),
                             .token = {}});
    }

  protected:
    void start() override {}
    void stop() noexcept override {}

  private:
    Commands commands_;
    minnow::Apps apps_;
};

} // namespace

std::unique_ptr<api::Apps> api::Apps::create(Loop &loop) {
    return std::make_unique<AppsModule>(loop);
}

} // namespace minnow
