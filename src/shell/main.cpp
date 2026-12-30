#include "base/files.hpp"
#include "base/loop.hpp"
#include "ctl/protocol.hpp"
#include "script/check.hpp"
#include "script/doc.hpp"
#include "script/value.hpp"
#include "shell/config.hpp"
#include "shell/control.hpp"
#include "shell/ending.hpp"
#include "shell/shell.hpp"
#include "shell/shot.hpp"

#include <charconv>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <memory>
#include <optional>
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

  minnow init [FOLDER]           Write an empty config to start from
  minnow check [--json] [FILE]   Find mistakes in a config without showing it
  minnow shot PICTURE.png        Draw a config with sample values into a file.
                                 "minnow shot --help" lists its options
  minnow doc [NAME...]           Explain names, such as ui.text or battery, or
                                 say how to write a config. "minnow doc check"
                                 and "minnow doc shot" explain these commands
  minnow --version

"minnowctl --help" explains how to control a running Minnow.
)";

constexpr const char *check_usage = R"(Usage: minnow check [--json] [FILE]

Runs a config with sample values, without showing anything and without changing
anything outside of Minnow. It fills every window, also closed ones, and tries
both sides of each condition and every handler. Then it does the same as if
there was no battery, no network and so on, and warns where that fails.

It prints each mistake with its file and line. The exit code is 0 if there are
no errors, 1 if there are, and 2 if the command is wrong. FILE is
~/.config/minnow/init.lua if it is not given.

An error ends the function it is in, so what comes after it is not checked. Run
it again when you have corrected one.

It does not look for the files of icons and pictures: "minnow shot" does, and
warns about those it cannot find. It cannot find mistakes in elements that are
never put into a window.
)";

constexpr const char *shot_usage = R"(Usage: minnow shot [OPTIONS] PICTURE.png

Draws the open windows of a config as they would be on a monitor, with sample
values and without showing anything.

  --config FILE    Another config than ~/.config/minnow/init.lua
  --window ID      Only this window, also if it is closed
  --monitor SIZE   The size of the monitor. 1280x720 if it is not given
  --scale NUMBER   Pixels for each logical pixel, to look closer. 1 to 4
  --background COLOR
                   What is behind the windows, such as "#336699". Squares in
                   two shades of gray if it is not given
  --click ID       Click on the element with this id first, such as a button
                   that opens a menu. ID:TEXT is a part of its text, by what it
                   says or by its link, such as "body:https://example.org"
  --right-click ID The same with the right mouse button
  --hover ID       Put the pointer on this element. Its tooltip is not drawn
  --type TEXT      Type a text into the entry that has the focus
  --key NAME       Press a key, such as enter, escape, tab, up or down
  --samples FILE   Other sample values, to see the config without a battery, with
                   a long title or with many networks

You can give the last five several times. They happen in this order, and only
the handlers for them run. What print() writes is shown here, and
minnow.settings remembers values until the picture is done. Nothing else happens
outside of the config: a click changes no volume and starts no program, and
timers do not run. The monitor is called DP-1.

Keys go only to windows that would get them on the screen, see "keyboard" of a
window. Popups are as on most compositors: one that a click opens gets keys. On
Sway, it also needs an entry for that.

The FILE for --samples is Lua. It returns the modules and fields that differ:

  return {
    battery = { available = false },
    network = { wifi_networks = { { name = "Home" }, { name = "Cafe" } } },
    apps = { search = function() return {} end },
  }

What a table does not say keeps its usual sample value. "available = false"
is enough to make the rest of a module nil or empty. For a single field that can
be nil, false means nil. A list can have any length. A function of a module can
be replaced with another one. "minnow doc network" lists the fields.
)";

// If the compositor throws Minnow out twice in this time, a third try is useless.
constexpr auto restart_pause = std::chrono::minutes(1);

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

int run_shell(const std::string &config) {
    const auto file = open_config(config);
    if (!file) {
        return fail(file.error().message);
    }
    const auto loop = Loop::create();
    if (!loop) {
        return fail(loop.error().message);
    }
    const auto ending = Ending::create(**loop);
    if (!ending) {
        return fail(ending.error().message);
    }
    auto connection = wayland::Connection::connect(**loop);
    if (!connection) {
        return fail(connection.error().message);
    }
    std::optional<Loop::Clock::time_point> restarted;
    for (;;) {
        const auto shell = Shell::create(**loop, std::move(*connection),
                                         {.config = *file,
                                          .images = {.helper = place("MINNOW_IMAGE", "")},
                                          .program = "/proc/self/exe",
                                          .lock_program = place("MINNOW_LOCK", MINNOW_LOCK)});
        if (!shell) {
            return fail(shell.error().message);
        }
        const auto control = listen(**loop, **shell);
        if (!control) {
            return fail(control.error().message);
        }
        const int code = (*loop)->run();
        if (Ending::asked()) {
            return success; // perhaps in the same moment as the connection was lost
        }
        if (!(*shell)->lost()) {
            return code;
        }
        // A compositor also ends the connection over a single wrong request. Not
        // everybody has something that starts Minnow again then. If the
        // compositor has quit, there is nothing to connect to.
        const auto now = Loop::Clock::now();
        if (restarted && now - *restarted < restart_pause) {
            return code;
        }
        restarted = now;
        connection = wayland::Connection::connect(**loop);
        if (!connection) {
            return code;
        }
        std::fputs("minnow: Starting again\n", stderr);
    }
}

int run(const std::string &config) {
    const int code = run_shell(config);
    // What is left now waits for a drive.
    Errand::leave_service(std::chrono::seconds(1));
    return code;
}

int check(std::span<const std::string> arguments) {
    std::string config;
    bool json = false;
    for (const auto &argument : arguments) {
        if (argument == "--help") {
            print(check_usage);
            return success;
        }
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
    const bool fine = script::check_apart(
        [&] { return script::check_file(**loop, file->folder, file->name); },
        [&](const script::Check &result) { print(json ? result.json() : result.text()); });
    return fine ? success : failed;
}

// "1920x1080"
std::optional<wayland::Size> read_size(std::string_view text) {
    wayland::Size size;
    const auto *end = text.data() + text.size();
    const auto width = std::from_chars(text.data(), end, size.width);
    if (width.ec != std::errc() || width.ptr == end || *width.ptr != 'x') {
        return std::nullopt;
    }
    const auto height = std::from_chars(width.ptr + 1, end, size.height);
    const auto fits = [](int side) { return side >= 1 && side <= 8192; };
    return height.ec == std::errc() && height.ptr == end && fits(size.width) && fits(size.height)
               ? std::optional(size)
               : std::nullopt;
}

int shot(std::span<const std::string> arguments) {
    ShotOptions options{.images = {.helper = place("MINNOW_IMAGE", "")}};
    std::string config, picture;
    bool valid = true;
    for (std::size_t i = 0; i < arguments.size(); ++i) {
        const auto &argument = arguments[i];
        if (argument == "--help") {
            print(shot_usage);
            return success;
        }
        if (!argument.starts_with('-')) {
            valid = valid && picture.empty();
            picture = argument;
            continue;
        }
        if (++i == arguments.size()) {
            valid = false;
            break;
        }
        const auto &value = arguments[i];
        if (argument == "--config") {
            config = value;
        } else if (argument == "--window") {
            options.window = value;
        } else if (argument == "--monitor") {
            const auto size = read_size(value);
            valid = valid && size;
            options.monitor = size.value_or(options.monitor);
        } else if (argument == "--background") {
            options.background = script::parse_color(value);
            valid = valid && options.background;
        } else if (argument == "--samples") {
            options.samples = value;
        } else if (argument == "--click") {
            options.actions.push_back({ShotOptions::Action::Kind::click, value});
        } else if (argument == "--right-click") {
            options.actions.push_back({ShotOptions::Action::Kind::right_click, value});
        } else if (argument == "--hover") {
            options.actions.push_back({ShotOptions::Action::Kind::hover, value});
        } else if (argument == "--type") {
            options.actions.push_back({ShotOptions::Action::Kind::type, value});
        } else if (argument == "--key") {
            options.actions.push_back({ShotOptions::Action::Kind::key, value});
        } else if (argument == "--scale") {
            const auto *end = value.data() + value.size();
            const auto read = std::from_chars(value.data(), end, options.scale);
            valid = valid && read.ec == std::errc() && read.ptr == end && options.scale >= 1 &&
                    options.scale <= 4;
        } else {
            valid = false;
        }
    }
    if (!valid || picture.empty()) {
        std::fputs(shot_usage, stderr);
        return wrong_usage;
    }
    auto file = open_config(config);
    if (!file) {
        return fail(file.error().message);
    }
    options.config = std::move(*file);
    const auto loop = Loop::create();
    if (!loop) {
        return fail(loop.error().message);
    }
    const auto taken = take_shot(**loop, options);
    if (!taken) {
        return fail(taken.error().message);
    }
    print(taken->output);
    bool broken = false;
    for (const auto &problem : taken->problems) {
        std::fprintf(stderr, "%s\n", problem.text().c_str());
        broken = broken || problem.severity == script::Problem::Severity::error;
    }
    if (taken->pixels.empty()) {
        return failed;
    }
    if (const auto written =
            write_file(picture, to_png(taken->width, taken->height, taken->pixels));
        !written) {
        return fail(written.error().message);
    }
    for (const auto &window : taken->closed) {
        print("Not in the picture, because it is closed: " + window + ". Draw it with --window " +
              window + "\n");
    }
    return broken ? failed : success;
}

int doc(std::span<const std::string> arguments) {
    const std::vector<std::string> everything{""};
    int result = success;
    for (const auto &name : arguments.empty() ? std::span(everything) : arguments) {
        if (name == "--help") {
            print(usage);
            continue;
        }
        const auto text = name == "check" ? Result<std::string>(check_usage)
                          : name == "shot"
                              ? shot_usage
                              : script::find_doc(place("MINNOW_DATA", MINNOW_DATA_FOLDER), name);
        if (text) {
            print((&name == arguments.data() || name.empty() ? "" : "\n") + *text);
        } else {
            result = fail(text.error().message);
        }
    }
    return result;
}

int init(std::span<const std::string> arguments) {
    if (arguments.size() > 1 ||
        (!arguments.empty() && arguments[0].starts_with('-') && arguments[0] != "--help")) {
        return misused();
    }
    if (!arguments.empty() && arguments[0] == "--help") {
        print(usage);
        return success;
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
    if (first == "shot") {
        return shot(rest);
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
