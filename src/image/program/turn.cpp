#include "image/program/turn.hpp"

#include <cstdint>
#include <linux/futex.h>
#include <sys/syscall.h>
#include <unistd.h>

namespace minnow::image {
namespace {

// std::atomic::wait() is only for threads of the same process.
void futex(void *word, int operation, std::uint32_t value) {
    syscall(SYS_futex, word, operation, value, nullptr, nullptr, 0);
}

} // namespace

void Turn::use(int wake) noexcept {
    for (;;) {
        auto expected = State::given;
        if (state_.compare_exchange_strong(expected, State::used)) {
            return;
        }
        state_ = State::wanted;
        const std::uint64_t one = 1;
        static_cast<void>(write(wake, &one, sizeof(one)));
        while (state_ == State::wanted) {
            futex(&state_, FUTEX_WAIT, static_cast<std::uint32_t>(State::wanted));
        }
    }
}

bool Turn::take_back() noexcept {
    auto expected = State::given;
    return state_.compare_exchange_strong(expected, State::taken_back);
}

void Turn::give() noexcept {
    state_ = State::given;
    futex(&state_, FUTEX_WAKE, 1);
}

} // namespace minnow::image
