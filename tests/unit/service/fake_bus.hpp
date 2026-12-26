#pragma once

#include "base/loop.hpp"
#include "base/reactive.hpp"
#include "service/bus.hpp"

#include <algorithm>
#include <array>
#include <csignal>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <functional>
#include <gtest/gtest.h>
#include <map>
#include <memory>
#include <spawn.h>
#include <string>
#include <sys/epoll.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <sys/wait.h>
#include <unistd.h>
#include <vector>

extern char **environ;

// A private message bus and programs on it, for tests of services.
namespace minnow::test {

using namespace std::chrono_literals;

// Runs a bus with nothing on it, in a folder of its own. There are two programs
// for that, and they do not agree about everything, so meson.build runs each
// test with both.
class Daemon {
  public:
    static bool wants_broker() { return std::getenv("MINNOW_TEST_BROKER") != nullptr; }

    explicit Daemon(bool broker = wants_broker()) : broker_(broker) {
        // The programs of a test may be there before the first bus of Minnow.
        EXPECT_TRUE(load_systemd());
        std::string name = std::filesystem::temp_directory_path() / "minnow-bus-XXXXXX";
        folder_ = mkdtemp(name.data());
        start();
    }
    ~Daemon() {
        stop();
        std::filesystem::remove_all(folder_);
    }
    Daemon(const Daemon &) = delete;
    Daemon &operator=(const Daemon &) = delete;

    const std::string &folder() const { return folder_; }
    std::string address() const { return "unix:path=" + folder_ + "/bus"; }

    void start() {
        const auto config = folder_ + "/config";
        std::ofstream(config)
            << "<busconfig><listen>" << address()
            << "</listen><policy context=\"default\">"
               "<allow send_destination=\"*\" eavesdrop=\"true\"/>"
               "<allow eavesdrop=\"true\"/><allow own=\"*\"/>"
               "</policy><limit name=\"service_start_timeout\">200</limit>"
               // As on a real session bus.
               "<limit name=\"max_match_rules_per_connection\">50000</limit><servicedir>"
            << folder_ << "</servicedir></busconfig>";
        if (broker_) {
            start_broker(config);
        } else {
            start_daemon(config);
        }
    }

    void stop() {
        if (pid_ > 0) {
            kill(pid_, SIGTERM);
            waitpid(pid_, nullptr, 0);
            pid_ = -1;
        }
        parent_.reset();
    }

    // Lets the bus start a program for a name, once ReloadConfig is called. Not
    // with the broker, which needs systemd for that.
    void add_service(const std::string &name, const std::string &command) {
        std::ofstream(folder_ + "/" + name + ".service")
            << "[D-BUS Service]\nName=" << name << "\nExec=" << command << "\n";
    }

  private:
    void start_daemon(const std::string &config) {
        const std::string option = "--config-file=" + config;
        std::array<int, 2> ends{};
        ASSERT_EQ(pipe2(ends.data(), O_CLOEXEC), 0);
        posix_spawn_file_actions_t actions;
        posix_spawn_file_actions_init(&actions);
        posix_spawn_file_actions_adddup2(&actions, ends[1], STDOUT_FILENO);
        // It ends with the test, even if that crashes.
        std::array<const char *, 9> arguments{"setpriv",           "--pdeathsig",  "TERM",
                                              "dbus-daemon",       "--nofork",     "--nopidfile",
                                              "--print-address=1", option.c_str(), nullptr};
        const int error = posix_spawnp(&pid_, arguments[0], &actions, nullptr,
                                       const_cast<char **>(arguments.data()), environ);
        posix_spawn_file_actions_destroy(&actions);
        close(ends[1]);
        // It prints its address when it is ready.
        std::array<char, 512> output{};
        const auto count = error == 0 ? read(ends[0], output.data(), output.size()) : 0;
        close(ends[0]);
        ASSERT_GT(count, 0) << "dbus-daemon did not start";
    }

    // The broker gets its socket from systemd and talks to it over another bus.
    // Here this does the first, and a bus of our own is the second.
    void start_broker(const std::string &config) {
        parent_ = std::make_unique<Daemon>(false);
        sockaddr_un address{.sun_family = AF_UNIX, .sun_path = {}};
        const auto path = folder_ + "/bus";
        ASSERT_LT(path.copy(address.sun_path, sizeof address.sun_path), sizeof address.sun_path);
        unlink(path.c_str());
        const int listener = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
        ASSERT_EQ(bind(listener, reinterpret_cast<sockaddr *>(&address), sizeof address), 0);
        ASSERT_EQ(listen(listener, 64), 0);
        posix_spawn_file_actions_t actions;
        posix_spawn_file_actions_init(&actions);
        posix_spawn_file_actions_adddup2(&actions, listener, 3);
        const std::string command =
            "export LISTEN_PID=$$ LISTEN_FDS=1 "
            "DBUS_SESSION_BUS_ADDRESS=" +
            parent_->address() + "; exec dbus-broker-launch --scope user --config-file " + config;
        std::array<const char *, 7> arguments{"setpriv", "--pdeathsig",   "TERM", "sh",
                                              "-c",      command.c_str(), nullptr};
        const int error = posix_spawnp(&pid_, arguments[0], &actions, nullptr,
                                       const_cast<char **>(arguments.data()), environ);
        posix_spawn_file_actions_destroy(&actions);
        close(listener);
        ASSERT_EQ(error, 0) << "dbus-broker did not start";
    }

    bool broker_;
    std::string folder_;
    pid_t pid_ = -1;
    std::unique_ptr<Daemon> parent_;
};

// Adds the value of a property to a message, as a variant.
using Value = std::function<void(sd_bus_message *)>;

inline Value value(const char *type, const std::string &text) {
    return
        [=](sd_bus_message *message) { sd_bus_message_append(message, "v", type, text.c_str()); };
}
template <typename... Values> Value value(const char *type, Values... values) {
    return [=](sd_bus_message *message) { sd_bus_message_append(message, "v", type, values...); };
}
inline Value bytes(std::vector<std::uint8_t> data) {
    return [data = std::move(data)](sd_bus_message *message) {
        sd_bus_message_open_container(message, 'v', "ay");
        sd_bus_message_append_array(message, 'y', data.data(), data.size());
        sd_bus_message_close_container(message);
    };
}

using Properties = std::map<std::string, Value>;

// Another program on the bus, run by the same loop. It has objects with
// properties, and answers other calls with what the test says.
class Peer {
  public:
    Peer(Loop &loop, const std::string &address, const std::vector<std::string> &names = {})
        : hook_(loop.on_prepare([this] { process(); })) {
        sd_bus_new(&bus_);
        sd_bus_set_address(bus_, address.c_str());
        sd_bus_set_bus_client(bus_, 1);
        sd_bus_negotiate_fds(bus_, 1);
        EXPECT_GE(sd_bus_start(bus_), 0);
        const char *name = "";
        EXPECT_GE(sd_bus_get_unique_name(bus_, &name), 0);
        name_ = name;
        for (const auto &wanted : names) {
            EXPECT_GT(sd_bus_request_name(bus_, wanted.c_str(), 0), 0) << wanted;
        }
        watch_ = std::move(*loop.watch(sd_bus_get_fd(bus_), EPOLLIN, [](std::uint32_t) {}));
    }
    ~Peer() {
        watch_ = {};
        sd_bus_flush_close_unref(bus_);
    }
    Peer(const Peer &) = delete;
    Peer &operator=(const Peer &) = delete;

    const std::string &name() const { return name_; }
    sd_bus *bus() const { return bus_; }

    // Path, interface, property.
    std::map<std::string, std::map<std::string, Properties>> objects;
    // The object that lists the others.
    std::string root = "/";
    // Answers a call and returns true, or leaves it to the peer.
    std::function<bool(const Message &call)> on_call;
    // "Interface.Member" of each call that arrived. Properties calls also have
    // the path.
    std::vector<std::string> calls;
    // Accepts changes from others.
    bool writable = true;

    std::size_t count(const std::string &call) const {
        return static_cast<std::size_t>(std::ranges::count(calls, call));
    }

    // Changes properties and tells everybody.
    void change(const std::string &path, const std::string &interface,
                const Properties &properties) {
        for (const auto &[name, value] : properties) {
            objects[path][interface][name] = value;
        }
        auto message = signal(path, "org.freedesktop.DBus.Properties", "PropertiesChanged");
        message.add("s", interface.c_str());
        append(message, properties);
        send(message.add("as", 0U));
    }
    // Says that a property changed, but not to what.
    void invalidate(const std::string &path, const std::string &interface,
                    const std::string &name) {
        send(signal(path, "org.freedesktop.DBus.Properties", "PropertiesChanged")
                 .add("sa{sv}as", interface.c_str(), 0U, 1U, name.c_str()));
    }
    // Adds an object and tells everybody.
    void add(const std::string &path, const std::map<std::string, Properties> &interfaces) {
        for (const auto &[interface, properties] : interfaces) {
            objects[path][interface] = properties;
        }
        auto message = signal(root, "org.freedesktop.DBus.ObjectManager", "InterfacesAdded");
        message.add("o", path.c_str());
        append(message, interfaces);
        send(message);
    }
    void remove(const std::string &path, const std::vector<std::string> &interfaces) {
        auto message = signal(root, "org.freedesktop.DBus.ObjectManager", "InterfacesRemoved");
        message.add("o", path.c_str()).open('a', "s");
        for (const auto &interface : interfaces) {
            message.add("s", interface.c_str());
            objects[path].erase(interface);
        }
        if (objects[path].empty()) {
            objects.erase(path);
        }
        send(message.close());
    }

    Message signal(const std::string &path, const char *interface, const char *member) const {
        sd_bus_message *message = nullptr;
        EXPECT_GE(sd_bus_message_new_signal(bus_, &message, path.c_str(), interface, member), 0);
        return Message::adopt(message);
    }
    Message method(const std::string &service, const std::string &path, const char *interface,
                   const char *member) const {
        sd_bus_message *message = nullptr;
        EXPECT_GE(sd_bus_message_new_method_call(bus_, &message, service.c_str(), path.c_str(),
                                                 interface, member),
                  0);
        return Message::adopt(message);
    }
    void send(const Message &message) const {
        ASSERT_TRUE(message);
        EXPECT_GE(sd_bus_send(bus_, message.get(), nullptr), 0);
    }
    // Sends a call and gives the answer to a function.
    void call(const Message &message, std::function<void(const Message &)> callback) {
        ASSERT_TRUE(message);
        std::uint64_t cookie = 0;
        EXPECT_GE(sd_bus_send(bus_, message.get(), &cookie), 0);
        waiting_[cookie] = std::move(callback);
    }
    void answer(const Message &call) const { send(Bus::answer(call)); }
    void refuse(const Message &call, const char *name, const char *text = "No") const {
        sd_bus_reply_method_errorf(call.get(), name, "%s", text);
    }
    // Hears a signal of somebody else.
    void listen(const std::string &rule) const {
        EXPECT_GE(sd_bus_call_method(bus_, "org.freedesktop.DBus", "/org/freedesktop/DBus",
                                     "org.freedesktop.DBus", "AddMatch", nullptr, nullptr, "s",
                                     rule.c_str()),
                  0);
    }
    std::vector<Message> signals;

    static void append(Message &message, const Properties &properties) {
        message.open('a', "{sv}");
        for (const auto &[name, value] : properties) {
            message.open('e', "sv").add("s", name.c_str());
            value(message.get());
            message.close();
        }
        message.close();
    }
    static void append(Message &message, const std::map<std::string, Properties> &interfaces) {
        message.open('a', "{sa{sv}}");
        for (const auto &[interface, properties] : interfaces) {
            message.open('e', "sa{sv}").add("s", interface.c_str());
            append(message, properties);
            message.close();
        }
        message.close();
    }

  private:
    void process() {
        for (;;) {
            sd_bus_message *raw = nullptr;
            const int result = sd_bus_process(bus_, &raw);
            const auto message = Message::adopt(raw);
            if (result < 0) {
                // The connection is closed, and its number may soon belong to another.
                watch_ = {};
            }
            if (result <= 0) {
                break;
            }
            if (message) {
                handle(message);
            }
        }
        sd_bus_flush(bus_);
    }

    void handle(const Message &message) {
        std::uint8_t type = 0;
        sd_bus_message_get_type(message.get(), &type);
        std::uint64_t cookie = 0;
        if (type == SD_BUS_MESSAGE_SIGNAL) {
            signals.push_back(message);
        } else if (type != SD_BUS_MESSAGE_METHOD_CALL) {
            sd_bus_message_get_reply_cookie(message.get(), &cookie);
            if (const auto found = waiting_.find(cookie); found != waiting_.end()) {
                const auto callback = std::move(found->second);
                waiting_.erase(found);
                callback(message);
            }
        } else {
            const auto path = std::string(message.path());
            auto name = std::string(message.interface()) + "." + std::string(message.member());
            if (message.interface() == "org.freedesktop.DBus.Properties") {
                name = std::string(message.member()) + " " + path;
            }
            calls.push_back(name);
            if (!(on_call && on_call(message))) {
                handle_call(message, path);
            }
        }
    }

    void handle_call(const Message &call, const std::string &path) {
        auto reader = call.read();
        std::string interface;
        std::string name;
        if (call.member() == "GetManagedObjects" && path == root) {
            auto reply = Bus::answer(call);
            reply.open('a', "{oa{sa{sv}}}");
            for (const auto &[object, interfaces] : objects) {
                reply.open('e', "oa{sa{sv}}").add("o", object.c_str());
                append(reply, interfaces);
                reply.close();
            }
            send(reply.close());
        } else if (call.interface() != "org.freedesktop.DBus.Properties" ||
                   !reader.read(interface) || !objects.contains(path) ||
                   !objects[path].contains(interface)) {
            refuse(call, SD_BUS_ERROR_UNKNOWN_METHOD, "There is no such method");
        } else if (call.member() == "GetAll") {
            auto reply = Bus::answer(call);
            append(reply, objects[path][interface]);
            send(reply);
        } else if (call.member() == "Get" && reader.read(name)) {
            auto reply = Bus::answer(call);
            objects[path][interface][name](reply.get());
            send(reply);
        } else if (call.member() == "Set" && writable && reader.read(name)) {
            // Any basic value.
            const char kind = [&] {
                char inner = 0;
                reader.inside([&](Reader &) { inner = reader.type(); });
                return inner;
            }();
            auto again = call.read();
            again.skip();
            again.skip();
            const char signature[] = {kind, 0};
            again.inside([&](Reader &) {
                if (bool flag = false; again.read(flag)) {
                    change(path, interface, {{name, value("b", static_cast<int>(flag))}});
                } else if (std::string text; again.read(text)) {
                    change(path, interface, {{name, value(signature, text)}});
                } else if (double number = 0; again.read(number)) {
                    change(path, interface, {{name, value("d", number)}});
                }
            });
            answer(call);
        } else {
            refuse(call, SD_BUS_ERROR_PROPERTY_READ_ONLY);
        }
    }

    std::string name_;
    sd_bus *bus_ = nullptr;
    Loop::Watch watch_;
    std::map<std::uint64_t, std::function<void(const Message &)>> waiting_;
    Loop::Hook hook_;
};

class BusTest : public testing::Test {
  protected:
    void TearDown() override {
        // They use variables of the test, which are gone.
        effects.clear();
        if (quiet) {
            // When nothing changes, nothing happens. But programs of the test have
            // just ended, and the bus may tell the services a little later.
            settle();
            const auto deadline = Loop::Clock::now() + 10s;
            for (auto time = 50ms; wakeups(time) != 0; time = 500ms) {
                ASSERT_LT(Loop::Clock::now(), deadline) << "something happens again and again";
            }
        }
    }

    // Counts how often something that reads values has to run.
    class Watch : public Effect {
      public:
        Watch(int &runs, std::function<void()> read) : runs_(runs), read_(std::move(read)) {}

      private:
        void run() override {
            ++runs_;
            read_();
        }
        int &runs_;
        std::function<void()> read_;
    };
    Scope effects;
    // False if a test ends while there is still something to wait for.
    bool quiet = true;

    // Runs the loop until the condition holds.
    void until(const std::function<bool()> &condition) {
        const auto deadline = Loop::Clock::now() + 20s;
        while (!condition()) {
            ASSERT_LT(Loop::Clock::now(), deadline) << "waited too long";
            loop->turn(20ms);
        }
    }

    // Handles everything that was sent so far, by asking the bus twice.
    void settle() {
        for (int i = 0; i < 2; ++i) {
            bool done = false;
            const auto call = bus.call(bus.method("org.freedesktop.DBus", "/org/freedesktop/DBus",
                                                  "org.freedesktop.DBus.Peer", "Ping"),
                                       20s, [&](const Bus::Reply &) { done = true; });
            until([&] { return done; });
        }
    }

    // Offers a program that only leaves a file behind when the bus starts it for
    // a name, and returns that file.
    std::filesystem::path add_lazy_service(const std::string &name) {
        const auto proof = daemon.folder() + "/started";
        daemon.add_service(name, "/usr/bin/touch " + proof);
        bool done = false;
        const auto call = bus.call(bus.method("org.freedesktop.DBus", "/org/freedesktop/DBus",
                                              "org.freedesktop.DBus", "ReloadConfig"),
                                   20s, [&](const Bus::Reply &) { done = true; });
        until([&] { return done; });
        return proof;
    }

    // How often the loop finds something to do in a while.
    int wakeups(Loop::Duration time) {
        const auto end = Loop::Clock::now() + time;
        int count = 0;
        while (Loop::Clock::now() < end) {
            const auto before = Loop::Clock::now();
            loop->turn(end - before);
            ++count;
        }
        return count - 1;
    }

    std::unique_ptr<Loop> loop = std::move(*Loop::create());
    Reactor reactor{*loop};
    Daemon daemon;
    Bus bus{*loop, daemon.address()};
};

} // namespace minnow::test
