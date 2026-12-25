# What every Canvas must be able to draw.
scenes = declare_dependency(
  include_directories: test_include,
  link_with: static_library('test-scenes', 'scenes.cpp',
    include_directories: [include, test_include]),
  dependencies: paint,
)
