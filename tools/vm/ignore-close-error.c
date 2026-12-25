// Test VMs only. VirtualBox's graphics driver reports an error whenever a
// buffer handle is closed. wlroots then rejects the buffer, so apps that draw
// with the GPU never open a window. Loaded into Seaside by "vm render N gpu".
#define _GNU_SOURCE
#include <dlfcn.h>
#include <errno.h>
#include <stdint.h>

int drmCloseBufferHandle(int fd, uint32_t handle) {
    int (*real)(int, uint32_t) = (int (*)(int, uint32_t))dlsym(RTLD_NEXT, "drmCloseBufferHandle");
    const int result = real(fd, handle);
    return result != 0 && errno == EINVAL ? 0 : result;
}
