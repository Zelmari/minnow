#include "base/loop.hpp"
#include "ctl/protocol.hpp"
#include "script/check.hpp"
#include "script/doc.hpp"
#include "shell/config.hpp"
#include "shell/control.hpp"
#include "shell/shell.hpp"

#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace minnow::shell {
namespace {

constexpr const char *usage = R"(Usage: minnow [--config FILE]

Shows the windows that a config describes, and reloads it when it changes.
FILE is ~/.config/minnow/init.lua if it is not given.

  minnow init [FOLDER]           Write a small config to start from
  minnow check [--json] [FILE]   Find mistakes in a config without showing it
  minnow doc [NAME]              Explain a name, such as ui.text or battery
  minnow --version

"minnowctl --help" explains how to control a running Minnow.
)";

enum Code : int { success = 0, failed = 1, wrong_usage = 2 };

int fail(const std::string &message) {
    std::fprintf(stderr, "minnow: %s\n", message.c_str());
    return failed;
}

void print(std::string_view text) {
    std::fwrite(text.data(), 1, text.size(), stdout);
}

int misused() {
    std::fputs(usage, stderr);
    return wrong_usage;
}

// Where something is installed. The variables are for running Minnow from the
// folder it was built in.
std::string place(const char *variable, const char *installed) {
    const char *given = std::getenv(variable);
    return given && *given != '\0' ? given : installed;
}

// A config that exists.
Result<ConfigFile> open_config(const std::string &given) {
    auto file = find_config(given);
    if (file && !exists(*file)) {
        return failure(missing_message(*file));
    }
    return file;
}

// Null if there is no place for the socket. Minnow works without it.
Result<std::unique_ptr<Control>> listen(Loop &loop, Shell &shell) {
    const auto path = ctl::socket_path();
    if (!path) {
        std::fprintf(stderr, "minnow: warning: minnowctl will not work: %s\n",
                     path.error().message.c_str());
        return nullptr;
    }
    return Control::create(
        loop, *path, [&shell](Control::Request request) { shell.handle(std::move(request)); });
}

int run(const std::string &config) {
    auto file = open_config(config);
    if (!file) {
        return fail(file.error().message);
    }
    const auto loop = Loop::create();
    if (!loop) {
        return fail(loop.error().message);
    }
    const auto signals = Signals::create(**loop, {SIGINT, SIGTERM}, [&](int) { (*loop)->quit(); });
    if (!signals) {
        return fail(signals.error().message);
    }
    auto connection = wayland::Connection::connect(**loop);
    if (!connection) {
        return fail(connection.error().message);
    }
    const auto shell = Shell::create(**loop, std::move(*connection),
                                     {.config = std::move(*file),
                                      .images = {.helper = place("MINNOW_IMAGE", "")},
                                      .program = "/proc/self/exe"});
    if (!shell) {
        return fail(shell.error().message);
    }
    const auto control = listen(**loop, **shell);
    if (!control) {
        return fail(control.error().message);
    }
    return (*loop)->run();
}

int check(std::span<const std::string> arguments) {
    std::string config;
    bool json = false;
    for (const auto &argument : arguments) {
        if (argument == "--json") {
            json = true;
        } else if (argument.starts_with('-') || !config.empty()) {
            return misused();
        } else {
            config = argument;
        }
    }
    const auto file = open_config(config);
    if (!file) {
        return fail(file.error().message);
    }
    const auto loop = Loop::create();
    if (!loop) {
        return fail(loop.error().message);
    }
    const auto result = script::check_file(**loop, file->folder, file->name);
    print(json ? result.json() : result.text());
    return result.failed() ? failed : success;
}

int doc(std::span<const std::string> arguments) {
    if (arguments.size() > 1) {
        return misused();
    }
    const auto text = script::find_doc(place("MINNOW_DATA", MINNOW_DATA_FOLDER),
                                       arguments.empty() ? "" : arguments[0]);
    if (!text) {
        return fail(text.error().message);
    }
    print(*text);
    return success;
}

int init(std::span<const std::string> arguments) {
    if (arguments.size() > 1) {
        return misused();
    }
    std::string folder;
    if (arguments.empty()) {
        const auto usual = find_config("");
        if (!usual) {
            return fail(usual.error().message);
        }
        folder = usual->folder;
    } else {
        folder = arguments[0];
    }
    const auto lines = script::init_config(place("MINNOW_DATA", MINNOW_DATA_FOLDER), folder);
    if (!lines) {
        return fail(lines.error().message);
    }
    for (const auto &line : *lines) {
        print(line + "\n");
    }
    return success;
}

int start(std::span<const std::string> arguments) {
    if (arguments.empty()) {
        return run("");
    }
    const auto &first = arguments[0];
    const auto rest = arguments.subspan(1);
    if (first == "--help" || first == "-h") {
        print(usage);
        return success;
    }
    if (first == "--version") {
        print("minnow " MINNOW_VERSION "\n");
        return success;
    }
    if (first == "--config" && rest.size() == 1) {
        return run(rest[0]);
    }
    if (first == "check") {
        return check(rest);
    }
    if (first == "doc") {
        return doc(rest);
    }
    if (first == "init") {
        return init(rest);
    }
    return misused();
}

} // namespace
} // namespace minnow::shell

int main(int argc, char **argv) {
    return minnow::shell::start(std::vector<std::string>(argv + 1, argv + argc));
}
