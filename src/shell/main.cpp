#include "base/loop.hpp"

#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <string_view>

int main(int argc, char **argv) {
    if (argc == 2 && std::string_view(argv[1]) == "--help") {
        std::puts("Usage: minnow [--help]");
        return EXIT_SUCCESS;
    }
    if (argc != 1) {
        std::fputs("Usage: minnow [--help]\n", stderr);
        return 2;
    }
    auto loop = minnow::Loop::create();
    if (!loop) {
        std::fprintf(stderr, "minnow: %s\n", loop.error().message.c_str());
        return EXIT_FAILURE;
    }
    const auto signals =
        minnow::Signals::create(**loop, {SIGINT, SIGTERM}, [&](int) { (*loop)->quit(); });
    if (!signals) {
        std::fprintf(stderr, "minnow: %s\n", signals.error().message.c_str());
        return EXIT_FAILURE;
    }
    return (*loop)->run();
}
