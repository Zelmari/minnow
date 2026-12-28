#pragma once

#include "base/loop.hpp"
#include "service/bus.hpp"

#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <sys/types.h>
#include <vector>

namespace minnow {

// Gives launched programs a scope of their own in systemd, next to the service of
// Minnow instead of inside of it. So they stay when Minnow stops or crashes,
// although systemd then ends everything that is left in the service.
//
// The program is already running, and nobody waits for this. Without a systemd for
// the user, or if it fails, the program stays where it is. This connects to the bus
// with the first program, and costs next to nothing before.
class AppScopes {
  public:
    explicit AppScopes(Loop &loop) : loop_(loop), limit_(loop, [this] { forget_all(); }) {}
    // Waits a moment for what systemd has not finished, in case Minnow ends now.
    ~AppScopes();
    AppScopes(const AppScopes &) = delete;
    AppScopes &operator=(const AppScopes &) = delete;

    // program: the leader of a session, see Commands::launch(). name: which app it
    // is, for the name of the scope.
    void add(pid_t program, std::string_view name);

    // "app-minnow-org.example.App-123.scope". Other characters than letters, digits,
    // ':', '_' and '.' are escaped in the way of systemd, and long names are cut.
    static std::string unit_name(std::string_view name, pid_t program, int attempt = 1);

  private:
    struct Job {
        pid_t program;
        std::string name;
        std::string unit{};
        int round = 1;
        Bus::Handle call{};
    };

    void start(Job &job, const std::vector<pid_t> &processes);
    void started(pid_t program, const Bus::Reply &reply);
    void failed(Job &job, const BusError &error);
    // With another scope. The program may have ended before it was in the first one, or
    // was alone in there and has taken it along, but what it started still runs.
    void start_again(Job &job);
    // Takes along what the program started before it was moved.
    void collect(Job &job);
    void remove(pid_t program);
    Job *find(pid_t program) noexcept;
    void forget_all() noexcept;

    Loop &loop_;
    std::shared_ptr<Bus> bus_; // null before the first program
    Loop::Timer limit_;        // for a systemd that does not answer
    Bus::Handle finished_;
    std::vector<std::unique_ptr<Job>> jobs_;
};

} // namespace minnow
