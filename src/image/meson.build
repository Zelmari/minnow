# The shell itself shrinks raw pictures, which may have millions of pixels. That
# takes a third of the time this way, for 11 KiB more code.
image_pixels = static_library('minnow-image-pixels', 'pixels.cpp', 'raw.cpp',
  include_directories: include,
  dependencies: [base, paint],
  cpp_args: get_option('optimization') == '3' ? ['-O3'] : [],
)
image_lib = static_library('minnow-images', 'cache.cpp', 'fit.cpp', 'helper.cpp', 'known.cpp',
  include_directories: include,
  dependencies: [base, paint],
  link_with: image_pixels,
  cpp_args: '-DMINNOW_IMAGE_PROGRAM="@0@"'.format(
    get_option('prefix') / get_option('libexecdir') / 'minnow' / 'minnow-image'),
)
image = declare_dependency(include_directories: include, link_with: image_lib,
  dependencies: [base, paint])

subdir('program')
