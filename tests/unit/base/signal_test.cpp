#include "base/signal.hpp"

#include <gtest/gtest.h>
#include <optional>
#include <string>

namespace minnow {
namespace {

TEST(Signal, CallsListenersInOrderUntilTheyAreDestroyed) {
    Signal<int> signal;
    signal.emit(0);
    std::string heard;
    auto first = signal.listen([&](int value) { heard += "a" + std::to_string(value); });
    {
        const auto second = signal.listen([&](int value) { heard += "b" + std::to_string(value); });
        signal.emit(1);
    }
    signal.emit(2);
    first = {};
    signal.emit(3);
    EXPECT_EQ(heard, "a1b1a2");
}

TEST(Signal, ListenersMayComeAndGoDuringACall) {
    Signal<> signal;
    std::string heard;
    std::optional<Signal<>::Listener> first, second, added;
    first = signal.listen([&] {
        heard += "1";
        first.reset();
        second.reset();
        added = signal.listen([&] { heard += "3"; });
    });
    second = signal.listen([&] { heard += "2"; });
    signal.emit();
    EXPECT_EQ(heard, "1");
    signal.emit();
    EXPECT_EQ(heard, "13");
}

TEST(Signal, MayBeDestroyedDuringACallAndBeforeItsListeners) {
    auto signal = std::make_unique<Signal<>>();
    int calls = 0;
    const auto first = signal->listen([&] {
        ++calls;
        signal.reset();
    });
    const auto second = signal->listen([&] { ++calls; });
    signal->emit();
    EXPECT_EQ(calls, 2);
    EXPECT_EQ(signal, nullptr);
}

} // namespace
} // namespace minnow
