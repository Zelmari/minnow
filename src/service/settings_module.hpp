#pragma once

#include "api/settings.hpp"
#include "service/settings.hpp"

namespace minnow {

// minnow.settings, with the file that all configs share.
class SettingsModule final : public api::Settings {
  public:
    explicit SettingsModule(Loop &loop);

    std::vector<std::string> names() override;
    std::optional<Data> get(std::string_view name, const std::optional<Data> &fallback) override;
    Result<void> set(std::string_view name, const Data &value) override;
    Result<void> remove(std::string_view name) override { return settings_.remove(name); }

    minnow::Settings &file() noexcept { return settings_; }

  protected:
    void start() override {}
    void stop() noexcept override {}

  private:
    FileWatcher watcher_;
    FileWriter writer_;
    minnow::Settings settings_;
};

} // namespace minnow
