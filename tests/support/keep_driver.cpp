// The leak checker cannot tell where memory comes from once the library that asked
// for it was unloaded. So this keeps Mesa loaded in builds with sanitizers. See
// libwayland_leak.cpp for what is known to leak.
#include <dlfcn.h>

#ifdef __SANITIZE_ADDRESS__
[[maybe_unused]] static void *const mesa = dlopen("libEGL_mesa.so.0", RTLD_NOW | RTLD_NODELETE);
#endif
