#pragma once

#include "fake_bus.hpp"

#include <algorithm>
#include <cstdint>
#include <gtest/gtest.h>
#include <string>
#include <utility>
#include <vector>

namespace minnow::test {

struct Note {
    std::string app = "App";
    std::uint32_t replaces = 0;
    std::string icon = {};
    std::string title = "Title";
    std::string body = {};
    std::vector<std::string> actions = {};
    Properties hints = {};
    std::int32_t timeout = -1;
};

// A program that sends notifications.
class App : public Peer {
  public:
    static constexpr const char *server = "org.freedesktop.Notifications";
    static constexpr const char *path = "/org/freedesktop/Notifications";
    using Peer::Peer;

    void send_note(const Note &note) {
        auto message = method(server, path, server, "Notify");
        message.add("susss", note.app.c_str(), note.replaces, note.icon.c_str(), note.title.c_str(),
                    note.body.c_str());
        message.open('a', "s");
        for (const auto &action : note.actions) {
            message.add("s", action.c_str());
        }
        message.close();
        append(message, note.hints);
        call(message.add("i", note.timeout), [this](const Message &reply) {
            std::uint32_t id = 0;
            reply.read().read(id);
            ids.push_back(id);
            log += "id ";
        });
    }
    void close(std::uint32_t id) {
        call(method(server, path, server, "CloseNotification").add("u", id),
             [this](const Message &reply) {
                 const auto *error = sd_bus_message_get_error(reply.get());
                 log += error ? std::string("error(") + error->message + ") " : "ok ";
             });
    }
    // All signals that arrived, such as "ActionInvoked(open) ", with the replies.
    std::string heard() {
        std::string text = std::exchange(log, {});
        for (const auto &signal : std::exchange(signals, {})) {
            if (signal.interface() != server) {
                continue;
            }
            auto reader = signal.read();
            std::uint32_t id = 0;
            std::uint32_t reason = 0;
            std::string word;
            EXPECT_TRUE(reader.read(id));
            EXPECT_TRUE(std::ranges::contains(ids, id));
            if (!reader.read(word) && reader.read(reason)) {
                word = std::to_string(reason);
            }
            text += std::string(signal.member()) + "(" + word + ") ";
        }
        return text;
    }

    std::vector<std::uint32_t> ids;
    std::string log;
};

} // namespace minnow::test
