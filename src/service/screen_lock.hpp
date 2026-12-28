#pragma once

#include "base/errand.hpp"
#include "base/files.hpp"
#include "base/process.hpp"
#include "base/reactive.hpp"
#include "service/app_scope.hpp"

#include <cstdint>
#include <expected>
#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace minnow {

// Locks the screen with minnow-lock, which goes on without Minnow, and knows whether
// one is running, no matter who started it.
class ScreenLock final : public Service {
  public:
    struct Failure : Error {
        enum class Kind : std::uint8_t { refused, unsupported, missing, timed_out, failed };
        Kind kind = Kind::failed;
    };
    using Done = std::function<void(const std::expected<void, Failure> &)>;
    struct Options {
        std::string program{}; // minnow-lock
        std::string config{};  // its lock.lua, or empty for the usual one
        // Whether the compositor can do it.
        std::function<bool()> supported{};
        // Hears of failures if nobody else does, and of what minnow-lock complains about.
        std::function<void(std::string_view)> problem{};
        // For an answer. minnow-lock itself needs up to 2 seconds if a monitor is off.
        Loop::Duration patience = std::chrono::seconds(20);
    };

    ScreenLock(Loop &loop, Options options);

    enum : Field { locked_field };
    // Whether the desktop is hidden.
    bool locked();

    // These work whether the service is in use or not.

    bool available() const;
    // done runs once, never during this call: when the desktop is hidden, or when it is
    // clear that it is not. A second lock screen is never started. may_unlock: whether
    // unlock() works for this one.
    void lock(bool may_unlock, Done done);
    void unlock();

  private:
    void start() override;
    void stop() noexcept override;
    void look();
    void launch();
    void finish(const std::expected<void, Failure> &result);
    void ended(const Exit &exit);
    void fail(Failure::Kind kind, std::string message);
    void answer(Done done, const std::expected<void, Failure> &result);

    Loop &loop_;
    Options options_;
    Commands commands_;
    AppScopes scopes_;
    Process process_;
    bool hidden_ = false; // by our process
    bool may_unlock_ = false;
    std::string complaint_;
    std::vector<Done> waiting_;
    Loop::Timer patience_;
    // While somebody reads it.
    std::optional<FileWatcher> files_;
    FileWatcher::Watch file_;
    Fd lock_;
    Loop::Watch lock_watch_;
    Loop::Timer again_; // only if nothing tells when the lock is over
    bool locked_ = false;
};

} // namespace minnow
