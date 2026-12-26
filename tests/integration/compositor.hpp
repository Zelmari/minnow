#pragma once

#include <map>
#include <string>
#include <sys/types.h>
#include <vector>

namespace minnow::test {

// A real compositor without a screen, in a folder of its own. It knows nothing
// about the session that runs the tests, and ends with this object.
class RealCompositor {
  public:
    // Skip the test if one of the programs is missing.
    static bool installed(const char *program);

    RealCompositor() = default;
    ~RealCompositor();
    RealCompositor(const RealCompositor &) = delete;
    RealCompositor &operator=(const RealCompositor &) = delete;

    // These return false if it does not start. The text is its configuration.
    bool start_sway(const std::string &config = "");
    bool start_labwc(const std::string &config);
    // It draws into a window of another compositor.
    bool start_niri(const RealCompositor &outer, const std::string &config);

    // Ends at once, as if it crashed.
    void kill();
    // Runs a program with this compositor's variables and waits for it.
    bool run(const std::vector<std::string> &command) const;

    pid_t process() const noexcept { return process_; }
    // The full path of its Wayland socket.
    const std::string &socket() const noexcept { return socket_; }
    const std::string &folder() const noexcept { return folder_; }
    // What a program started by it would find in its environment.
    const char *variable(const char *name) const;
    // What it said, for when a test fails.
    std::string log() const;

    std::map<std::string, std::string, std::less<>> variables;

  private:
    bool start(const std::vector<std::string> &command);
    pid_t spawn(const std::vector<std::string> &command, const std::string &output) const;
    // Waits until a file with this beginning and end appears, and returns its path.
    std::string wait_for(const std::string &beginning, const std::string &end) const;

    std::string folder_;
    std::string socket_;
    pid_t process_ = 0;
};

} // namespace minnow::test
