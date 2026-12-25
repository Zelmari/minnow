image_lib = static_library('minnow-images', 'fit.cpp', 'pixels.cpp', 'raw.cpp',
  include_directories: include,
  dependencies: [base, paint],
)
image = declare_dependency(include_directories: include, link_with: image_lib,
  dependencies: [base, paint])

subdir('program')
