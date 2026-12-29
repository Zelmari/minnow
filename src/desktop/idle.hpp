#pragma once

#include "api/idle.hpp"
#include "wayland/connection.hpp"
#include "wayland/idle.hpp"
#include "wayland/keep_awake.hpp"

#include <chrono>
#include <cstdint>
#include <memory>
#include <string_view>
#include <vector>

namespace minnow::desktop {

// Notices when nobody uses the computer, as minnow.idle. The compositor keeps the time,
// so nothing runs here until it has something to say. The connection must outlive it.
//
// Watches with the same time share one timer of the compositor. A new config makes its
// watches before those of the old one go, so a reload neither starts the time anew nor
// forgets that the user is away.
class IdleModule final : public api::Idle {
  public:
    explicit IdleModule(wayland::Connection &connection);
    ~IdleModule() override;

    bool available() override { return connection_.supports(wayland::Protocol::idle_notify); }
    bool keep_awake() override { return keep_awake_ != nullptr; }
    Result<void> set_keep_awake(bool value) override;
    Result<api::IdleWatch *> watch(const api::IdleWatchOptions &options) override;

  protected:
    void start() override;
    void stop() noexcept override { support_changed_ = {}; }

  private:
    class Watch;
    struct Timer {
        std::chrono::milliseconds after{};
        bool ignore_keep_awake = false;
        bool idle = false;
        // Null while there is no input device.
        std::unique_ptr<wayland::IdleWatch> notification{};
    };
    using GlobalListener = Signal<const wayland::Connection::Global &>::Listener;

    Timer &timer(std::chrono::milliseconds after, bool ignore_keep_awake);
    void start(Timer &timer);
    void change(Timer &timer, bool idle);
    // The input devices or the protocol are not what they were.
    void start_missing();
    void start_again();
    void leave(Watch &watch) noexcept;
    void remove(Watch &watch) noexcept;
    Watch *find(std::int64_t id) const noexcept;

    wayland::Connection &connection_;
    std::vector<std::unique_ptr<Timer>> timers_;
    std::vector<std::unique_ptr<Watch>> watches_; // sorted by id
    std::int64_t last_id_ = 0;
    std::unique_ptr<wayland::KeepAwake> keep_awake_;
    Signal<>::Listener support_changed_;
    GlobalListener global_added_, global_removed_; // only while something is watched
};

} // namespace minnow::desktop
