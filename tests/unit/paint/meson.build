# The kernels again, without any code for a certain processor.
portable_kernels = static_library('paint-portable', meson.project_source_root() / 'src/paint/kernels.cpp',
  include_directories: include,
  cpp_args: kernel_args + ['-DMINNOW_KERNELS=portable', '-DMINNOW_PORTABLE'],
)

test('paint', executable('test-paint', 'kernels_test.cpp', 'picture_test.cpp', 'pictures_test.cpp',
  'raster_test.cpp',
  dependencies: [paint, picture, scenes, cairo_canvas, gtest], link_with: portable_kernels),
  suite: 'unit',
)
