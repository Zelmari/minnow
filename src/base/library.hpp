#pragma once

#include "base/error.hpp"

#include <dlfcn.h>
#include <string>
#include <utility>

namespace minnow {

// A library that is loaded when something first needs it. Linking it instead
// would cost memory in every program, even if no config uses it.
class Library {
  public:
    static Result<Library> open(const char *file) {
        void *handle = dlopen(file, RTLD_NOW | RTLD_LOCAL);
        if (!handle) {
            const char *reason = dlerror();
            return failure(reason ? reason : file);
        }
        return Library(handle);
    }
    Library(Library &&other) noexcept : handle_(std::exchange(other.handle_, nullptr)) {}
    Library &operator=(Library &&other) noexcept {
        std::swap(handle_, other.handle_);
        return *this;
    }
    ~Library() {
        if (handle_) {
            dlclose(handle_);
        }
    }

    // Fills in a pointer to a function. False if the library does not have it.
    template <typename Function> bool find(Function *&function, const char *name) const {
        function = reinterpret_cast<Function *>(dlsym(handle_, name));
        return function != nullptr;
    }
    // Leaves it loaded until the program ends.
    void keep() noexcept { handle_ = nullptr; }

  private:
    explicit Library(void *handle) noexcept : handle_(handle) {}
    void *handle_;
};

} // namespace minnow
