// Loaded into sway and labwc with LD_PRELOAD. wlroots only shares pictures with programs
// if it knows the number of a graphics card. With this, it also does so while it draws
// with the software renderer. The pictures are in ordinary memory, from /dev/udmabuf, and
// no graphics card is opened.
#define WLR_USE_UNSTABLE
#include <dlfcn.h>
#include <fcntl.h>
#include <stdint.h>
#include <stdlib.h>
#include <sys/mman.h>
#include <unistd.h>
#include <wlr/render/allocator.h>
#include <wlr/render/interface.h>
#include <wlr/render/wlr_renderer.h>
#include <xf86drm.h>

static int card = -1;

static int get_drm_fd(struct wlr_renderer *renderer) {
    (void)renderer;
    return card;
}

struct wlr_renderer *wlr_renderer_autocreate(struct wlr_backend *backend) {
    struct wlr_renderer *(*next)(struct wlr_backend *);
    *(void **)&next = dlsym(RTLD_NEXT, "wlr_renderer_autocreate");
    struct wlr_renderer *renderer = next(backend);
    if (renderer == NULL || card >= 0) {
        return renderer;
    }
    // The table must stay where it is, because wlroots compares its address.
    union {
        const struct wlr_renderer_impl *fixed;
        struct wlr_renderer_impl *table;
    } functions = {.fixed = renderer->WLR_PRIVATE.impl};
    const uintptr_t size = (uintptr_t)sysconf(_SC_PAGESIZE);
    const uintptr_t page = (uintptr_t)&functions.table->get_drm_fd / size * size;
    if (mprotect((void *)page, size, PROT_READ | PROT_WRITE) != 0) {
        abort();
    }
    functions.table->get_drm_fd = get_drm_fd;
    card = open("/dev/udmabuf", O_RDWR | O_CLOEXEC);
    return renderer;
}

// Here it must not know the card, or it would ask that for memory.
struct wlr_allocator *wlr_allocator_autocreate(struct wlr_backend *backend,
                                               struct wlr_renderer *renderer) {
    struct wlr_allocator *(*next)(struct wlr_backend *, struct wlr_renderer *);
    *(void **)&next = dlsym(RTLD_NEXT, "wlr_allocator_autocreate");
    const int known = card;
    card = -1;
    struct wlr_allocator *allocator = next(backend, renderer);
    card = known;
    return allocator;
}

// What libdrm says about the card, and whether that can use the picture of a program.
static char *nodes[DRM_NODE_MAX] = {[DRM_NODE_PRIMARY] = "/dev/udmabuf"};
static drmDevice pretended = {.nodes = nodes, .available_nodes = 1 << DRM_NODE_PRIMARY};

int drmGetDeviceFromDevId(dev_t number, uint32_t flags, drmDevicePtr *device) {
    (void)number;
    (void)flags;
    *device = &pretended;
    return 0;
}

void drmFreeDevice(drmDevicePtr *device) {
    *device = NULL;
}

int drmPrimeFDToHandle(int device, int picture, uint32_t *handle) {
    (void)device;
    (void)picture;
    *handle = 1;
    return 0;
}

int drmCloseBufferHandle(int device, uint32_t handle) {
    (void)device;
    (void)handle;
    return 0;
}

// A graphics card tells everybody who reads a picture to wait until it is drawn. The
// software renderer cannot, so wlroots would say that a picture of a window is ready while
// it is still being copied, and Minnow would sometimes show it half done. So here the
// compositor waits for its drawing itself.
void glFlush(void) {
    void (*finish)(void);
    *(void **)&finish = dlsym(RTLD_NEXT, "glFinish");
    finish();
}
