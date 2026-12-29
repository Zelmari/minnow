#include "service/screen_lock.hpp"

#include "base/session.hpp"
#include "service/set_field.hpp"

#include <sys/epoll.h>
#include <unistd.h>
#include <utility>

namespace minnow {
namespace {

// Exit code of minnow-lock.
constexpr int refused = 3;

} // namespace

ScreenLock::ScreenLock(Loop &loop, Options options)
    : loop_(loop), options_(std::move(options)), commands_(loop), scopes_(loop),
      patience_(loop,
                [this] {
                    // Ours says that only once, but may have had to lock again.
                    if (find_lock()) {
                        return finish({});
                    }
                    fail(Failure::Kind::timed_out, "minnow-lock has not locked the screen in time");
                }),
      again_(loop, [this] { look(); }) {}

bool ScreenLock::locked() {
    read(locked_field);
    return locked_;
}

bool ScreenLock::available() const {
    return options_.supported() && access(options_.program.c_str(), X_OK) == 0;
}

void ScreenLock::start() {
    if (const auto path = lock_file()) {
        files_.emplace(loop_);
        if (auto watch = files_->file(*path, [this] { look(); }, {})) {
            file_ = std::move(*watch);
        }
    }
    look();
}

void ScreenLock::stop() noexcept {
    file_ = {};
    files_.reset();
    lock_watch_ = {};
    again_.stop();
    lock_.reset();
    locked_ = false;
}

void ScreenLock::look() {
    lock_watch_ = {};
    auto found = find_lock();
    lock_ = std::move(found.end);
    if (lock_) {
        if (auto watch = loop_.watch(lock_.get(), 0, [this](auto) { look(); })) {
            lock_watch_ = std::move(*watch);
        }
    }
    if (found.locked && !lock_watch_) {
        again_.start(std::chrono::seconds(1));
    } else {
        again_.stop();
    }
    set_field(*this, locked_field, locked_, found.locked);
}

void ScreenLock::answer(Done done, const std::expected<void, Failure> &result) {
    if (done) {
        loop_.defer([done = std::move(done), result] { done(result); });
    } else if (!result) {
        options_.problem(result.error().message);
    }
}

void ScreenLock::finish(const std::expected<void, Failure> &result) {
    patience_.stop();
    for (auto &done : std::exchange(waiting_, {})) {
        answer(std::move(done), result);
    }
}

void ScreenLock::fail(Failure::Kind kind, std::string message) {
    finish(std::unexpected(Failure{{.message = std::move(message)}, kind}));
}

void ScreenLock::lock(bool may_unlock, Done done) {
    if (find_lock()) {
        answer(std::move(done), {});
        return;
    }
    waiting_.push_back(std::move(done));
    may_unlock_ = may_unlock;
    if (!process_.running()) {
        launch();
    } else if (!patience_.running()) {
        patience_.start(options_.patience);
    }
}

void ScreenLock::launch() {
    if (!options_.supported()) {
        fail(Failure::Kind::unsupported, "The lock screen needs the Wayland protocol "
                                         "ext_session_lock_manager_v1, which this compositor "
                                         "lacks");
        return;
    }
    // What it reads and writes are pipes to Minnow. It never waits for them.
    Command command{.arguments = {options_.program, "--ready-fd", "1"}};
    if (may_unlock_) {
        command.arguments.insert(command.arguments.end(), {"--unlock-fd", "0"});
    }
    if (!options_.config.empty()) {
        command.arguments.insert(command.arguments.end(), {"--config", options_.config});
    }
    complaint_.clear();
    auto process = commands_.start(
        command, {.on_line =
                      [this](std::string_view) {
                          hidden_ = true;
                          if (used()) {
                              look();
                          }
                          finish({});
                      },
                  .on_error_line =
                      [this](std::string_view line) {
                          if (hidden_) {
                              options_.problem(line);
                              return;
                          }
                          constexpr std::string_view prefix = "minnow-lock: ";
                          line.remove_prefix(line.starts_with(prefix) ? prefix.size() : 0);
                          complaint_ = line;
                      },
                  .on_exit = [this](const Exit &exit) { ended(exit); },
                  .input = may_unlock_,
                  .stays = true});
    if (!process) {
        const bool missing = access(options_.program.c_str(), F_OK) != 0;
        fail(missing ? Failure::Kind::missing : Failure::Kind::failed, process.error().message);
        return;
    }
    process_ = std::move(*process);
    // systemd ends everything that is in the service of Minnow together with it.
    scopes_.add(process_.pid(), "minnow-lock");
    patience_.start(options_.patience);
}

void ScreenLock::ended(const Exit &exit) {
    process_ = {};
    if (std::exchange(hidden_, false)) {
        // Somebody wanted a lock after the end of this one, and before we heard of it.
        if (!waiting_.empty()) {
            launch();
        }
        return;
    }
    if (exit.code == refused) {
        fail(Failure::Kind::refused,
             complaint_.empty() ? "The compositor did not lock the screen" : complaint_);
    } else {
        fail(Failure::Kind::failed, "minnow-lock did not lock the screen" +
                                        (complaint_.empty() ? std::string() : ": " + complaint_));
    }
}

void ScreenLock::unlock() {
    // Fails if that was not allowed when the screen was locked.
    if (process_.running()) {
        static_cast<void>(process_.write("\n"));
    }
}

} // namespace minnow
