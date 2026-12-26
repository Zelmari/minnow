#include "integration/compositor.hpp"

#include <cerrno>
#include <chrono>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#include <filesystem>
#include <fstream>
#include <gtest/gtest.h>
#include <iterator>
#include <sys/prctl.h>
#include <sys/wait.h>
#include <thread>
#include <unistd.h>

namespace minnow::test {

namespace {

void write(const std::string &path, const std::string &text) {
    std::ofstream(path) << text;
}

} // namespace

bool RealCompositor::installed(const char *program) {
    for (const auto *folder : {"/usr/bin/", "/usr/local/bin/"}) {
        if (access((std::string(folder) + program).c_str(), X_OK) == 0) {
            return true;
        }
    }
    return false;
}

RealCompositor::~RealCompositor() {
    if (process_ != 0) {
        ::kill(process_, SIGTERM);
        for (int i = 0; i < 300 && process_ != 0; ++i) {
            if (waitpid(process_, nullptr, WNOHANG) == process_) {
                process_ = 0;
            } else {
                std::this_thread::sleep_for(std::chrono::milliseconds(10));
            }
        }
        kill();
    }
    if (!folder_.empty()) {
        std::filesystem::remove_all(folder_);
    }
}

void RealCompositor::kill() {
    if (process_ != 0) {
        ::kill(process_, SIGKILL);
        waitpid(process_, nullptr, 0);
        process_ = 0;
    }
}

const char *RealCompositor::variable(const char *name) const {
    const auto place = variables.find(name);
    return place == variables.end() ? nullptr : place->second.c_str();
}

std::string RealCompositor::log() const {
    std::ifstream file(folder_ + "/log");
    return {std::istreambuf_iterator<char>(file), {}};
}

pid_t RealCompositor::spawn(const std::vector<std::string> &command,
                            const std::string &output) const {
    std::vector<std::string> environment{"PATH=/usr/local/bin:/usr/bin:/bin", "LANG=C.UTF-8"};
    for (const auto &[name, value] : variables) {
        environment.push_back(name + "=" + value);
    }
    std::vector<char *> arguments, pointers;
    for (const auto &argument : command) {
        arguments.push_back(const_cast<char *>(argument.c_str()));
    }
    for (const auto &variable : environment) {
        pointers.push_back(const_cast<char *>(variable.c_str()));
    }
    arguments.push_back(nullptr);
    pointers.push_back(nullptr);
    const auto process = fork();
    if (process == 0) {
        // Nothing stays behind if the test crashes.
        prctl(PR_SET_PDEATHSIG, SIGKILL);
        const int log = open(output.c_str(), O_WRONLY | O_CREAT | O_APPEND | O_CLOEXEC, 0600);
        if (log >= 0 && dup2(log, STDOUT_FILENO) >= 0 && dup2(log, STDERR_FILENO) >= 0) {
            execvpe(arguments.front(), arguments.data(), pointers.data());
            dprintf(STDERR_FILENO, "%s: %s\n", arguments.front(), std::strerror(errno));
        }
        _exit(127);
    }
    return process;
}

bool RealCompositor::run(const std::vector<std::string> &command) const {
    int status = -1;
    waitpid(spawn(command, folder_ + "/run.log"), &status, 0);
    return WIFEXITED(status) && WEXITSTATUS(status) == 0;
}

std::string RealCompositor::wait_for(const std::string &beginning, const std::string &end) const {
    for (int i = 0; i < 2000; ++i) {
        for (const auto &file : std::filesystem::directory_iterator(folder_)) {
            const auto name = file.path().filename().string();
            if (name.starts_with(beginning) && name.ends_with(end)) {
                return file.path();
            }
        }
        if (waitpid(process_, nullptr, WNOHANG) == process_) {
            return {};
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    return {};
}

bool RealCompositor::start(const std::vector<std::string> &command) {
    process_ = spawn(command, folder_ + "/log");
    return process_ > 0;
}

bool RealCompositor::start_sway(const std::string &config) {
    std::string folder = testing::TempDir() + "/minnow-sway-XXXXXX";
    folder_ = mkdtemp(folder.data());
    variables = {{"XDG_RUNTIME_DIR", folder_},
                 {"HOME", folder_},
                 {"WLR_BACKENDS", "headless"},
                 {"WLR_RENDERER", "pixman"},
                 {"WLR_LIBINPUT_NO_DEVICES", "1"}};
    write(folder_ + "/config",
          "xwayland disable\noutput HEADLESS-1 resolution 1280x720\n" + config);
    if (!start({"sway", "-c", folder_ + "/config"})) {
        return false;
    }
    // Without the lock file, which ends in ".lock".
    socket_ = wait_for("wayland-", "1");
    if (socket_.empty()) {
        return false;
    }
    variables["SWAYSOCK"] = wait_for("sway-ipc.", ".sock");
    variables["WAYLAND_DISPLAY"] = std::filesystem::path(socket_).filename();
    return !variables["SWAYSOCK"].empty();
}

bool RealCompositor::start_labwc(const std::string &config) {
    std::string folder = testing::TempDir() + "/minnow-labwc-XXXXXX";
    folder_ = mkdtemp(folder.data());
    variables = {{"XDG_RUNTIME_DIR", folder_},
                 {"HOME", folder_},
                 {"WLR_BACKENDS", "headless"},
                 {"WLR_RENDERER", "pixman"},
                 {"WLR_LIBINPUT_NO_DEVICES", "1"}};
    write(folder_ + "/rc.xml", config);
    if (!start({"labwc", "-C", folder_})) {
        return false;
    }
    socket_ = wait_for("wayland-", "0");
    variables["WAYLAND_DISPLAY"] = std::filesystem::path(socket_).filename();
    return !socket_.empty();
}

bool RealCompositor::start_niri(const RealCompositor &outer, const std::string &config) {
    std::string folder = testing::TempDir() + "/minnow-niri-XXXXXX";
    folder_ = mkdtemp(folder.data());
    variables = {{"XDG_RUNTIME_DIR", folder_},
                 {"HOME", folder_},
                 {"LIBGL_ALWAYS_SOFTWARE", "1"},
                 {"WAYLAND_DISPLAY", outer.socket()}};
    write(folder_ + "/config.kdl", "hotkey-overlay { skip-at-startup; }\n" + config);
    if (!start({"niri", "-c", folder_ + "/config.kdl"})) {
        return false;
    }
    variables["NIRI_SOCKET"] = wait_for("niri.", ".sock");
    socket_ = wait_for("wayland-", "1");
    variables["WAYLAND_DISPLAY"] = std::filesystem::path(socket_).filename();
    return !socket_.empty() && !variables["NIRI_SOCKET"].empty();
}

} // namespace minnow::test
