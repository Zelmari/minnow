#pragma once

#include <cstdint>

// What a test can do with fake_module.cpp after it was loaded.
namespace minnow::gpu {

struct FakeModule {
    bool lost;
    // Fail the next time.
    bool no_memory, cannot_draw, cannot_open;
    // That exist now.
    int devices, pictures, shaders;
    int compiled;       // so far
    std::uint64_t card; // that was asked for
};
using FakeModuleFunction = FakeModule *();

// Its pictures are ordinary memory with this gap after each row.
inline constexpr int fake_gap = 5;
// As a shader, this fills everything with one color.
inline constexpr const char *fake_shader = "yellow";

} // namespace minnow::gpu
