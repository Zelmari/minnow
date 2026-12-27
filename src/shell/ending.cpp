#include "shell/ending.hpp"

#include <array>
#include <atomic>
#include <cerrno>
#include <csignal>
#include <cstdint>
#include <string_view>
#include <sys/epoll.h>
#include <sys/eventfd.h>
#include <unistd.h>

namespace minnow::shell {
namespace {

constexpr std::array signals{SIGTERM, SIGINT};
// For the loop to hear of it, and then for everything to be closed.
constexpr unsigned patience = 1, patience_to_close = 5;

// What the handlers use. They may run at any moment, so they only make calls
// that signal(7) allows.
std::atomic<int> event = -1;
std::atomic<int> received = 0;

void on_signal(int signal) {
    const int error = errno;
    if (received.exchange(signal) == 0) {
        const std::uint64_t one = 1;
        (void)!write(event, &one, sizeof(one));
        alarm(patience);
    }
    errno = error;
}

// The end that the signal would have had without a handler.
void on_alarm(int) {
    constexpr std::string_view text = "minnow: warning: it hung, so it was ended by force\n";
    (void)!write(STDERR_FILENO, text.data(), text.size());
    std::signal(received, SIG_DFL);
    std::raise(received);
}

void handle(int signal, void (*handler)(int)) {
    struct sigaction action{};
    action.sa_handler = handler;
    action.sa_flags = SA_RESTART;
    sigemptyset(&action.sa_mask);
    sigaction(signal, &action, nullptr);
}

} // namespace

Result<std::unique_ptr<Ending>> Ending::create(Loop &loop) {
    std::unique_ptr<Ending> ending(new Ending(loop));
    event = eventfd(0, EFD_NONBLOCK | EFD_CLOEXEC);
    if (event < 0) {
        return system_failure("Could not receive signals", errno);
    }
    auto watch = loop.watch(event, EPOLLIN, [self = ending.get()](std::uint32_t) { self->end(); });
    if (!watch) {
        return std::unexpected(std::move(watch.error()));
    }
    ending->watch_ = std::move(*watch);
    received = 0;
    handle(SIGALRM, on_alarm);
    for (const int signal : signals) {
        handle(signal, on_signal);
    }
    return ending;
}

bool Ending::asked() noexcept {
    return received != 0;
}

void Ending::end() {
    std::uint64_t count = 0;
    (void)!read(event, &count, sizeof(count));
    alarm(patience_to_close);
    loop_.quit();
}

Ending::~Ending() {
    alarm(0);
    for (const int signal : signals) {
        std::signal(signal, SIG_DFL);
    }
    std::signal(SIGALRM, SIG_DFL);
    watch_ = {};
    if (event >= 0) {
        close(event.exchange(-1));
    }
}

} // namespace minnow::shell
