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
keep_driver = files('keep_driver.cpp')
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
  wayland_protocols / 'staging/security-context/security-context-v1.xml',
  meson.current_source_dir() / 'virtual-keyboard-unstable-v1.xml', # not in any package
]
  name = fs.stem(file)
  control_code += custom_target(name + '-client-header', input: file, output: name + '-client.h',
    command: [wayland_scanner, 'client-header', '@INPUT@', '@OUTPUT@'],
  )
  control_code += custom_target(name + '-code', input: file, output: name + '-protocol.c',
    command: [wayland_scanner, 'private-code', '@INPUT@', '@OUTPUT@'],
  )
endforeach
# Optional, and never part of Minnow. It runs inside of the compositor, so it has no
# sanitizer.
wlroots = dependency('wlroots-0.20', required: false)
libdrm = dependency('libdrm', required: false)
pretend_card = []
if wlroots.found() and libdrm.found()
  pretend_card = shared_module('pretend-card', 'pretend_card.c',
    c_args: ['-D_GNU_SOURCE', '-Wno-pedantic', '-fvisibility=default'],
    dependencies: [wlroots.partial_dependency(compile_args: true, includes: true),
      libdrm.partial_dependency(compile_args: true, includes: true)],
    override_options: ['b_sanitize=none', 'b_lto=false'],
  )
endif
test_desktop = declare_dependency(
  include_directories: test_include,
  link_with: static_library('minnow-test-desktop', 'desktop.cpp', control_code,
    dependencies: [wayland_client, xkbcommon],
    include_directories: test_include,
    cpp_args: '-DPRETEND_CARD="@0@"'.format(
      wlroots.found() and libdrm.found() ? pretend_card.full_path() : ''),
  ),
)
with_desktop = executable('with-desktop', 'with_desktop.cpp', dependencies: [test_desktop, wayland_client])

# The driver's software renderer, with pictures that others can use as well.
software_gpu = shared_module('software-gpu', 'software_gpu.cpp',
  name_prefix: '',
  dependencies: gpu,
  cpp_args: '-DMINNOW_BUILT_GPU_MODULE="@0@"'.format(gpu_module.full_path()),
  link_args: '-Wl,--version-script,' + meson.project_source_root() / 'src/gpu/module/exports.map',
)
