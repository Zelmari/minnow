#include "service/pipewire.hpp"

#include <dlfcn.h>

namespace minnow {

Result<std::unique_ptr<PipeWireLibrary>> PipeWireLibrary::load() {
    std::unique_ptr<PipeWireLibrary> library(new PipeWireLibrary);
    library->handle_ = dlopen("libpipewire-0.3.so.0", RTLD_NOW | RTLD_LOCAL);
    if (!library->handle_) {
        return failure(std::string("Could not load PipeWire, so there is no sound control: ") +
                       dlerror());
    }
    const char *missing = nullptr;
    const auto find = [&](auto &function, const char *name) {
        function = reinterpret_cast<std::remove_reference_t<decltype(function)>>(
            dlsym(library->handle_, name));
        if (!function) {
            missing = name;
        }
    };
    find(library->init, "pw_init");
    find(library->deinit, "pw_deinit");
    find(library->loop_new, "pw_loop_new");
    find(library->loop_destroy, "pw_loop_destroy");
    find(library->context_new, "pw_context_new");
    find(library->context_connect, "pw_context_connect");
    find(library->context_destroy, "pw_context_destroy");
    find(library->core_disconnect, "pw_core_disconnect");
    find(library->properties_new_dict, "pw_properties_new_dict");
    find(library->proxy_destroy, "pw_proxy_destroy");
    if (missing) {
        library->deinit = nullptr;
        return failure(std::string("This version of PipeWire is too old: it has no ") + missing);
    }
    library->init(nullptr, nullptr);
    return library;
}

PipeWireLibrary::~PipeWireLibrary() {
    if (deinit) {
        deinit();
    }
    if (handle_) {
        dlclose(handle_);
    }
}

} // namespace minnow
