#pragma once

#include "base/error.hpp"

#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace minnow {

// A .desktop file, which describes an app. See the Desktop Entry
// Specification of freedesktop.org.
struct DesktopEntry {
    struct Action {
        std::string id;
        std::string name;
        std::string icon;
        std::string exec;
    };

    std::string name;
    std::string generic_name;
    std::string comment;
    std::vector<std::string> keywords;
    std::string icon;
    std::string exec;
    // A program that has to be there for the app to be of use.
    std::string try_exec;
    std::string folder;
    std::string window_class;
    std::vector<Action> actions;
    bool terminal = false;
    // Deleted by the user, or not meant for menus or this desktop.
    bool hidden = false;
    bool no_display = false;

    // Languages come first to last, such as "de_AT" and "de". Desktops are the
    // names in XDG_CURRENT_DESKTOP. Nothing if this is not an app.
    static std::optional<DesktopEntry> parse(std::string_view text,
                                             std::span<const std::string> languages,
                                             std::span<const std::string> desktops);
};

// What a message in the user's language can be marked with, the best one first.
std::vector<std::string> languages_from_environment();

// Turns an Exec line into the arguments of each program to start. That is one
// program, or one for every target if the app can open only one at a time.
// Targets are paths or URLs. The path is where the entry was found.
Result<std::vector<std::vector<std::string>>> expand_exec(std::string_view exec,
                                                          const DesktopEntry &entry,
                                                          const std::string &path,
                                                          std::span<const std::string> targets);

} // namespace minnow
