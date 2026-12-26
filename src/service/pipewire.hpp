#pragma once

#include "base/error.hpp"

#include <memory>
#include <pipewire/pipewire.h>

namespace minnow {

// libpipewire, loaded while this exists. The other functions in its headers are
// inline and need no symbols.
class PipeWireLibrary {
  public:
    static Result<std::unique_ptr<PipeWireLibrary>> load();
    ~PipeWireLibrary();
    PipeWireLibrary(const PipeWireLibrary &) = delete;
    PipeWireLibrary &operator=(const PipeWireLibrary &) = delete;

    decltype(&pw_init) init;
    decltype(&pw_deinit) deinit = nullptr;
    decltype(&pw_loop_new) loop_new;
    decltype(&pw_loop_destroy) loop_destroy;
    decltype(&pw_context_new) context_new;
    decltype(&pw_context_connect) context_connect;
    decltype(&pw_context_destroy) context_destroy;
    decltype(&pw_core_disconnect) core_disconnect;
    decltype(&pw_properties_new_dict) properties_new_dict;
    decltype(&pw_proxy_destroy) proxy_destroy;

  private:
    PipeWireLibrary() noexcept = default;
    void *handle_ = nullptr;
};

} // namespace minnow
