#include "service/systemd.hpp"

#include "base/library.hpp"

namespace minnow {

#define MINNOW_DEFINE(name) decltype(&::name) name = nullptr;
MINNOW_SYSTEMD_FUNCTIONS(MINNOW_DEFINE)
#undef MINNOW_DEFINE

namespace {

Result<void> load() {
    auto library = Library::open("libsystemd.so.0");
    if (!library) {
        return failure("Everything that uses the D-Bus needs libsystemd, which could not be "
                       "loaded: " +
                       library.error().message);
    }
    const char *missing = nullptr;
#define MINNOW_FIND(name)                                                                          \
    if (!library->find(name, #name)) {                                                             \
        missing = #name;                                                                           \
    }
    MINNOW_SYSTEMD_FUNCTIONS(MINNOW_FIND)
#undef MINNOW_FIND
    if (missing) {
        return failure(std::string("This version of libsystemd is too old for Minnow: it has no ") +
                       missing);
    }
    library->keep();
    return {};
}

} // namespace

const Result<void> &load_systemd() {
    static const Result<void> result = load();
    return result;
}

} // namespace minnow
