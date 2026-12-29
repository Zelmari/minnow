#pragma once

// The <sys/pidfd.h> of some glibc versions, such as that of Ubuntu 26.04, does not say
// that its functions are C functions. C++ would then look for other names.
extern "C" {
#include <sys/pidfd.h>
}
