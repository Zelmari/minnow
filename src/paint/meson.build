# The inner loops are compiled for each kind of processor and chosen when the
# program starts. Results must not depend on which one runs, so the compiler may
# not combine multiplications and additions, which rounds differently.
kernel_args = ['-ffp-contract=off', '-fno-math-errno']
release = get_option('optimization') == '3'
fast = release ? ['-O3'] : []
kernels = [
  static_library('minnow-paint-baseline', 'kernels.cpp', include_directories: include,
    cpp_args: kernel_args + fast + ['-DMINNOW_KERNELS=baseline']),
]
if host_machine.cpu_family() == 'x86_64'
  kernels += static_library('minnow-paint-avx2', 'kernels.cpp', include_directories: include,
    cpp_args: kernel_args + fast + ['-mavx2', '-DMINNOW_KERNELS=avx2'])
endif

# The code around them gains nothing from being unrolled.
small = release ? ['-O2'] : []

paint = declare_dependency(
  include_directories: include,
  link_with: static_library('minnow-paint', 'raster.cpp', 'shapes.cpp', 'curves.cpp',
    'damage.cpp', 'gradient.cpp', 'best.cpp',
    include_directories: include, cpp_args: kernel_args + small, link_with: kernels),
  dependencies: base,
)
