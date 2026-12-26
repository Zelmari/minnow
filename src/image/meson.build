image_lib = static_library('minnow-images', 'cache.cpp', 'fit.cpp', 'helper.cpp', 'known.cpp',
  'pixels.cpp', 'raw.cpp',
  include_directories: include,
  dependencies: [base, paint],
  cpp_args: '-DMINNOW_IMAGE_PROGRAM="@0@"'.format(
    get_option('prefix') / get_option('libexecdir') / 'minnow' / 'minnow-image'),
)
image = declare_dependency(include_directories: include, link_with: image_lib,
  dependencies: [base, paint])

subdir('program')
