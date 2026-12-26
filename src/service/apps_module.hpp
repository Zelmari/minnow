#pragma once

#include "api/apps.hpp"
#include "service/apps.hpp"

#include <functional>
#include <string>

namespace minnow {

// The installed apps for configs, which is what api::Apps::create() returns.
class AppsModule final : public api::Apps {
  public:
    explicit AppsModule(Loop &loop);

    std::vector<api::App> all() override;
    std::vector<api::App> search(std::string_view text, std::int64_t most) override;
    std::optional<api::App> find(std::string_view id) override;
    Result<void> launch(const api::AppsLaunchOptions &options) override;

    // Returns a token that lets an app bring its window to the front, or an
    // empty text. Asked each time an app is started.
    std::function<std::string()> activation_token;

  protected:
    void start() override {}
    void stop() noexcept override {}

  private:
    Commands commands_;
    minnow::Apps apps_;
};

} // namespace minnow
