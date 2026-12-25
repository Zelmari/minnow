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

wayland_server = dependency('wayland-server', version: '>=1.24')

server_headers = []
foreach file : protocol_files
  name = fs.stem(file)
  server_headers += custom_target(name + '-server-header', input: file,
    output: name + '-server.h',
    command: [wayland_scanner, 'server-header', '@INPUT@', '@OUTPUT@'],
  )
endforeach

# A compositor for tests that need to decide exactly what it does.
test_compositor = declare_dependency(
  include_directories: include_directories('..'),
  sources: server_headers,
  link_with: static_library('minnow-test-compositor', 'compositor.cpp', server_headers,
    dependencies: [base, protocols, wayland, wayland_server],
    include_directories: [include, include_directories('..')],
  ),
  dependencies: [base, protocols, wayland, wayland_server],
)
