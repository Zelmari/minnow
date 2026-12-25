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
