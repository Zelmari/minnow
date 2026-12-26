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

libwayland_leak = files('libwayland_leak.cpp')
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
  include_directories: test_include,
  sources: server_headers,
  link_with: static_library('minnow-test-compositor', 'compositor.cpp', server_headers,
    dependencies: [base, protocols, wayland, wayland_server],
    include_directories: [include, test_include],
  ),
  dependencies: [base, protocols, wayland, wayland_server],
)

# Real compositors without a screen.
control_code = []
foreach file : [
  wlr_protocols / 'unstable/wlr-output-management-unstable-v1.xml',
  wlr_protocols / 'unstable/wlr-virtual-pointer-unstable-v1.xml',
  # wlroots has it, but no package installs it.
  meson.project_source_root() / 'tests/protocols/virtual-keyboard-unstable-v1.xml',
]
  name = fs.stem(file)
  control_code += custom_target(name + '-client-header', input: file, output: name + '-client.h',
    command: [wayland_scanner, 'client-header', '@INPUT@', '@OUTPUT@'],
  )
  control_code += custom_target(name + '-code', input: file, output: name + '-protocol.c',
    command: [wayland_scanner, 'private-code', '@INPUT@', '@OUTPUT@'],
  )
endforeach
test_desktop = declare_dependency(
  include_directories: test_include,
  link_with: static_library('minnow-test-desktop', 'desktop.cpp', control_code,
    dependencies: [wayland_client, xkbcommon],
    include_directories: test_include,
  ),
)
with_desktop = executable('with-desktop', 'with_desktop.cpp', dependencies: [test_desktop, wayland_client])
