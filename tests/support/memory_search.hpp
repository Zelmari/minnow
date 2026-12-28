#pragma once

#include <array>
#include <cstddef>
#include <cstdio>
#include <fstream>
#include <string>
#include <string_view>

namespace minnow::test {

#ifdef __SANITIZE_ADDRESS__
inline constexpr bool can_search_memory = false; // some of it must not be read
#else
inline constexpr bool can_search_memory = true;
#endif

// How often a text appears in the memory of this process. It is given backwards,
// so that the search does not find itself.
[[gnu::noinline]] inline int count_in_memory(std::string_view backwards) {
    std::ifstream maps("/proc/self/maps");
    int found = 0;
    for (std::string line; can_search_memory && std::getline(maps, line);) {
        unsigned long begin = 0;
        unsigned long end = 0;
        std::array<char, 5> access{};
        if (std::sscanf(line.c_str(), "%lx-%lx %4s", &begin, &end, access.data()) != 3 ||
            !std::string_view(access.data()).starts_with("rw") || line.contains("[v")) {
            continue;
        }
        const auto *memory = reinterpret_cast<const volatile char *>(begin); // NOLINT
        for (std::size_t at = 0; at + backwards.size() <= end - begin; ++at) {
            std::size_t same = 0;
            while (same < backwards.size() &&
                   memory[at + same] == backwards[backwards.size() - 1 - same]) {
                ++same;
            }
            found += same == backwards.size() ? 1 : 0;
        }
    }
    return found;
}

} // namespace minnow::test
