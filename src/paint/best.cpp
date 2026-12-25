#include "paint/kernels.hpp"

namespace minnow::paint {

const Kernels &best_kernels() {
#ifdef __x86_64__
    if (__builtin_cpu_supports("avx2")) {
        return kernels_avx2();
    }
#endif
    return kernels_baseline();
}

} // namespace minnow::paint
