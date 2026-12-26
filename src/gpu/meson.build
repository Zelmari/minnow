# The part that everybody may link. It knows nothing about graphics drivers.
gpu_module_name = 'minnow-gpu.so'
gpu_args = ['-DMINNOW_VERSION="@0@"'.format(meson.project_version())]
gpu = declare_dependency(
  include_directories: include,
  compile_args: gpu_args,
  link_with: static_library('minnow-gpu', 'gpu.cpp', 'live_window.cpp', 'window.cpp',
    include_directories: include,
    dependencies: [base, paint, wayland],
    cpp_args: gpu_args + [
      '-DMINNOW_GPU_MODULE="@0@"'.format(gpu_module_name),
      '-DMINNOW_LIBRARIES="@0@"'.format(get_option('prefix') / get_option('libdir') / 'minnow'),
    ],
  ),
  dependencies: [base, paint, wayland],
)

# A library with unique symbols cannot be unloaded. These keep them out, also those
# from other parts.
unloadable = {
  'cpp_args': ['-fno-gnu-unique'],
  'link_args': ['-Wl,--exclude-libs,ALL'],
}

# The module itself, loaded with dlopen when something needs it.
gpu_module = shared_module('minnow-gpu', 'module/canvas.cpp', 'module/egl.cpp', 'module/gl.cpp',
  'module/module.cpp', 'module/textures.cpp',
  name_prefix: '',
  include_directories: include,
  cpp_args: gpu_args + unloadable['cpp_args'],
  link_args: unloadable['link_args'],
  dependencies: [base, paint, dependency('egl', version: '>=1.5'), dependency('glesv2'),
    dependency('gbm', version: '>=21.1')],
  install: true,
  install_dir: get_option('libdir') / 'minnow',
)
