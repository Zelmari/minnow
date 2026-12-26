#pragma once

#include "desktop/compositor.hpp"
#include "server.hpp"

#include <algorithm>
#include <optional>
#include <random>

namespace minnow::desktop {

// Connects an adapter to a compositor that the test plays.
class AdapterTest : public SocketTest {
  protected:
    void connect(Compositor::Kind kind, const std::string &path) {
        // The server notices that the last connection is gone.
        compositor.reset();
        loop->turn({});
        loop->turn({});
        ended.reset();
        changes = 0;
        auto connected = Compositor::connect(*loop, {.kind = kind, .path = path},
                                             {.changed = [this] { ++changes; },
                                              .ended =
                                                  [this](bool unusable) {
                                                      ended = unusable;
                                                      compositor.reset();
                                                  }});
        ASSERT_TRUE(connected) << connected.error().message;
        compositor = std::move(*connected);
    }
    // Lets everything that was sent arrive.
    void settle() {
        for (int i = 0; i < 5; ++i) {
            loop->turn(std::chrono::milliseconds(2));
        }
    }
    const Compositor::Window *window(std::uint64_t key) const {
        const auto place = std::ranges::find(compositor->windows(), key, &Compositor::Window::key);
        return place == compositor->windows().end() ? nullptr : &*place;
    }
    // The name of the workspace, "none", or "gone" if there is no such window.
    std::string workspace_of(std::uint64_t key) const {
        const auto *found = window(key);
        if (!found) {
            return "gone";
        }
        if (!found->workspace) {
            return "none";
        }
        const auto place = std::ranges::find(compositor->workspaces(), *found->workspace,
                                             &Compositor::Workspace::key);
        return place == compositor->workspaces().end() ? "unknown" : place->name;
    }
    static std::size_t count(std::string_view text, std::string_view part) {
        std::size_t result = 0;
        for (auto at = text.find(part); at != std::string_view::npos;
             at = text.find(part, at + part.size())) {
            ++result;
        }
        return result;
    }
    // Damages a message. Mostly it only gets values of the wrong type, because
    // whatever is not valid JSON ends the connection at once.
    static std::string damage(std::string text, std::mt19937 &random) {
        const auto pick = [&](std::size_t size) { return size == 0 ? 0 : random() % size; };
        static constexpr std::string_view values[] = {
            "null",   "-1",   "1e99", "[]", "{}", "\"\"", "18446744073709551616",
            "[[{}]]", "true", "7"};
        const bool valid = pick(20) != 0;
        for (auto left = 1 + pick(3); left != 0; --left) {
            const auto at = pick(text.size());
            if (valid) {
                const auto colon = text.find("\":", at);
                const auto end = text.find_first_of(",}]", colon);
                if (colon != std::string::npos && end != std::string::npos &&
                    text.find_first_of("[{", colon) > end) {
                    text.replace(colon + 2, end - colon - 2, values[pick(std::size(values))]);
                }
            } else if (pick(2) == 0) {
                text.erase(at, pick(20));
            } else if (!text.empty()) {
                text[at] = static_cast<char>(random());
            }
        }
        std::erase(text, '\n');
        return text;
    }

    std::unique_ptr<Compositor> compositor;
    int changes = 0;
    // Set when the connection ended, to whether it is unusable.
    std::optional<bool> ended;
    // How many connections survived damaged messages.
    int survived = 0;
};

} // namespace minnow::desktop
