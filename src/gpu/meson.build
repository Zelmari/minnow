# The part that everybody may link. It knows nothing about graphics drivers.
gpu_module_name = 'minnow-gpu.so'
gpu_args = ['-DMINNOW_VERSION="@0@"'.format(meson.project_version())]
gpu = declare_dependency(
  include_directories: include,
  compile_args: gpu_args,
  link_with: static_library('minnow-gpu', 'gpu.cpp',
    include_directories: include,
    dependencies: base,
    cpp_args: gpu_args + [
      '-DMINNOW_GPU_MODULE="@0@"'.format(gpu_module_name),
      '-DMINNOW_LIBRARIES="@0@"'.format(get_option('prefix') / get_option('libdir') / 'minnow'),
    ],
  ),
  dependencies: [base, paint],
)
