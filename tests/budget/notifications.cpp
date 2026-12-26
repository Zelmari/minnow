// What notifications cost: with none, one and a hundred, with pictures, and
// after they are gone. Everything happens on a bus of its own.
// With "idle" it keeps a hundred in the list, without popups, until it is
// stopped, so that tools/measure can watch it.

#include "service/notifications.hpp"
#include "../unit/service/notifying_app.hpp"
#include "image/raw.hpp"

#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <malloc.h>
#include <spawn.h>
#include <string>
#include <string_view>
#include <sys/prctl.h>
#include <sys/wait.h>

namespace minnow {
namespace {

using namespace std::chrono_literals;

int private_kib() {
    int total = 0;
    if (std::FILE *file = std::fopen("/proc/self/smaps_rollup", "r")) {
        char line[256];
        while (std::fgets(line, sizeof(line), file) != nullptr) {
            int value = 0;
            if (std::sscanf(line, "Private_Clean: %d", &value) == 1 ||
                std::sscanf(line, "Private_Dirty: %d", &value) == 1) {
                total += value;
            }
        }
        std::fclose(file);
    }
    return total;
}

double cpu_time() {
    return 1000.0 * static_cast<double>(std::clock()) / CLOCKS_PER_SEC;
}

test::Value picture(int side, int red) {
    return [=](sd_bus_message *message) {
        std::vector<std::uint8_t> bytes(static_cast<std::size_t>(side) * side * 4,
                                        static_cast<std::uint8_t>(red));
        sd_bus_message_open_container(message, 'v', "(iiibiiay)");
        sd_bus_message_open_container(message, 'r', "iiibiiay");
        sd_bus_message_append(message, "iiibii", side, side, side * 4, 1, 8, 4);
        sd_bus_message_append_array(message, 'y', bytes.data(), bytes.size());
        sd_bus_message_close_container(message);
        sd_bus_message_close_container(message);
    };
}

// The program that sends them: PROGRAM send ADDRESS COUNT SIDE
int send(const std::string &address, int count, int side) {
    prctl(PR_SET_PDEATHSIG, SIGKILL);
    const auto loop = Loop::create();
    if (!loop || !load_systemd()) {
        return EXIT_FAILURE;
    }
    test::App app(**loop, address);
    for (int i = 0; i < count; ++i) {
        test::Properties hints{{"desktop-entry", test::value("s", "org.example.Chat")}};
        if (side > 0) {
            hints["image-data"] = picture(side, i);
        }
        app.send_note({.app = "Chat",
                       .title = "Message " + std::to_string(i),
                       .body = "Are you coming <b>tonight</b>? We meet at eight, as always.",
                       .actions = {"default", "Open", "reply", "Answer"},
                       .hints = std::move(hints)});
        while (app.ids.size() <= static_cast<std::size_t>(i)) {
            (*loop)->turn(1ms);
        }
    }
    return EXIT_SUCCESS;
}

class Program {
  public:
    Program(Loop &loop, std::string address, std::string self)
        : loop_(loop), address_(std::move(address)), self_(std::move(self)), bus_(loop, address_),
          notifications_(bus_), hold_(notifications_) {
        while (!notifications_.available()) {
            loop_.turn();
        }
    }
    // Another process sends them. Returns the milliseconds of processor time that
    // receiving them takes.
    double receive(int count, int side = 0) {
        int events = 0;
        const auto start = cpu_time();
        const auto added = notifications_.on_added.listen([&](auto *) { ++events; });
        const auto count_text = std::to_string(count);
        const auto side_text = std::to_string(side);
        std::array<const char *, 6> arguments{self_.c_str(),     "send",
                                              address_.c_str(),  count_text.c_str(),
                                              side_text.c_str(), nullptr};
        pid_t child = 0;
        if (posix_spawn(&child, self_.c_str(), nullptr, nullptr,
                        const_cast<char **>(arguments.data()), environ) != 0) {
            std::exit(EXIT_FAILURE);
        }
        // The actions go away together with their program.
        while (waitpid(child, nullptr, WNOHANG) == 0 || events < count ||
               !notifications_.all().front()->actions().empty()) {
            loop_.turn(5ms);
        }
        return cpu_time() - start;
    }
    void hide() {
        for (auto *item : notifications_.popups()) {
            static_cast<void>(item->set_popup(false));
        }
    }
    void clear() {
        notifications_.dismiss_all();
        loop_.turn(0ms);
    }

  private:
    Loop &loop_;
    std::string address_;
    std::string self_;
    Bus bus_;
    Notifications notifications_;
    Source::Hold hold_;
};

} // namespace
} // namespace minnow

int main(int argc, char **argv) {
    using namespace minnow;
    if (argc == 5 && std::string_view(argv[1]) == "send") {
        return send(argv[2], std::atoi(argv[3]), std::atoi(argv[4]));
    }
    auto loop = Loop::create();
    if (!loop) {
        return EXIT_FAILURE;
    }
    // First, because programs that start later inherit which signals are blocked.
    const test::Daemon daemon;
    const auto signals = Signals::create(**loop, {SIGTERM, SIGINT}, [&](int) { (*loop)->quit(); });
    const Reactor reactor(**loop);
    if (argc == 2 && std::string_view(argv[1]) == "idle") {
        Program program(**loop, daemon.address(), "/proc/self/exe");
        program.receive(97);
        // Only small copies of these are kept.
        program.receive(3, 2000);
        program.hide();
        (*loop)->run();
        return EXIT_SUCCESS;
    }

    int last = private_kib();
    const int before = last;
    const auto report = [&](const char *what) {
        const int now = private_kib();
        std::printf("%-32s %6d KiB, %+d\n", what, now - before, now - last);
        last = now;
    };
    Program program(**loop, daemon.address(), "/proc/self/exe");
    report("started");
    program.receive(1);
    report("1 notification");
    const double time = program.receive(99);
    report("100 notifications");
    std::printf("processor time for each: %.2f ms\n", time / 99);
    program.clear();
    report("all dismissed");
    program.receive(1, 128);
    report("1 with a picture");
    program.receive(99, 128);
    report("100 with pictures");
    program.clear();
    report("all dismissed");
    malloc_trim(0);
    report("after malloc_trim");
    std::printf("processor time for a picture of 2000 x 2000: %.1f ms\n",
                program.receive(3, 2000) / 3);
    report("3 with large pictures");
    program.clear();
    report("all dismissed");
    return EXIT_SUCCESS;
}
