# Helpers for the tests of all parts.
libpng = dependency('libpng')
cairo = dependency('cairo')

test_include = include_directories('..')

# Writes and compares pictures.
picture = declare_dependency(
  include_directories: test_include,
  link_with: static_library('test-picture', 'picture.cpp',
    include_directories: [include, test_include], dependencies: [gtest, libpng],
    cpp_args: '-DMINNOW_PICTURES="@0@"'.format(meson.current_source_dir() / '..' / 'pictures')),
  dependencies: [gtest, base],
)

# Draws the same with Cairo.
cairo_canvas = declare_dependency(
  link_with: static_library('test-cairo-canvas', 'cairo_canvas.cpp',
    dependencies: [picture, paint, cairo]),
  dependencies: [picture, paint, cairo],
)
