#include "base/loop.hpp"
#include "ctl/protocol.hpp"
#include "script/check.hpp"
#include "shell/config.hpp"
#include "shell/control.hpp"
#include "shell/shell.hpp"

#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <memory>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace {

constexpr const char *usage = R"(Usage: minnow [--config FILE]
       minnow check [--json] [FILE]

Shows the windows that a config describes. Without FILE, the config is
~/.config/minnow/init.lua. "minnow check" finds mistakes in it without showing
anything.
)";

int fail(const std::string &message) {
    std::fprintf(stderr, "minnow: %s\n", message.c_str());
    return EXIT_FAILURE;
}

// Null if there is no place for the socket. Minnow works without it.
minnow::Result<std::unique_ptr<minnow::shell::Control>> listen(minnow::Loop &loop,
                                                               minnow::shell::Shell &shell) {
    const auto path = minnow::ctl::socket_path();
    if (!path) {
        std::fprintf(stderr, "minnow: warning: minnowctl will not work: %s\n",
                     path.error().message.c_str());
        return nullptr;
    }
    return minnow::shell::Control::create(
        loop, *path,
        [&shell](minnow::shell::Control::Request request) { shell.handle(std::move(request)); });
}

int check(const std::string &config, bool json) {
    const auto file = minnow::shell::find_config(config);
    if (!file) {
        return fail(file.error().message);
    }
    if (!minnow::shell::exists(*file)) {
        return fail(minnow::shell::missing_message(*file));
    }
    const auto loop = minnow::Loop::create();
    if (!loop) {
        return fail(loop.error().message);
    }
    const auto result = minnow::script::check_file(**loop, file->folder, file->name);
    const auto text = json ? result.json() : result.text();
    std::fwrite(text.data(), 1, text.size(), stdout);
    return result.failed() ? EXIT_FAILURE : EXIT_SUCCESS;
}

int run(const std::string &config) {
    auto file = minnow::shell::find_config(config);
    if (!file) {
        return fail(file.error().message);
    }
    auto loop = minnow::Loop::create();
    if (!loop) {
        return fail(loop.error().message);
    }
    if (!minnow::shell::exists(*file)) {
        return fail(minnow::shell::missing_message(*file));
    }
    const auto signals =
        minnow::Signals::create(**loop, {SIGINT, SIGTERM}, [&](int) { (*loop)->quit(); });
    if (!signals) {
        return fail(signals.error().message);
    }
    auto connection = minnow::wayland::Connection::connect(**loop);
    if (!connection) {
        return fail(connection.error().message);
    }
    const auto shell = minnow::shell::Shell::create(
        **loop, std::move(*connection), {.config = std::move(*file), .program = "/proc/self/exe"});
    if (!shell) {
        return fail(shell.error().message);
    }
    const auto control = listen(**loop, **shell);
    if (!control) {
        return fail(control.error().message);
    }
    return (*loop)->run();
}

} // namespace

int main(int argc, char **argv) {
    const std::vector<std::string_view> arguments(argv + 1, argv + argc);
    std::string config;
    const bool checking = !arguments.empty() && arguments.front() == "check";
    bool json = false;
    for (std::size_t i = checking ? 1 : 0; i < arguments.size(); ++i) {
        const auto argument = arguments[i];
        if (argument == "--help" || argument == "-h") {
            std::fputs(usage, stdout);
            return EXIT_SUCCESS;
        }
        if (argument == "--config" && i + 1 < arguments.size()) {
            config = arguments[++i];
        } else if (checking && argument == "--json") {
            json = true;
        } else if (checking && !argument.starts_with('-') && config.empty()) {
            config = argument;
        } else {
            std::fputs(usage, stderr);
            return 2;
        }
    }
    return checking ? check(config, json) : run(config);
}
