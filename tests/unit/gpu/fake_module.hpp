#pragma once

// What a test can do with fake_module.cpp after it was loaded.
namespace minnow::gpu {

struct FakeModule {
    bool lost;
    int devices; // that exist now
};
using FakeModuleFunction = FakeModule *();

} // namespace minnow::gpu
