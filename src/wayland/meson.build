fs = import('fs')
wayland_client = dependency('wayland-client', version: '>=1.24')
xkbcommon = dependency('xkbcommon', version: '>=1.5')
wayland_scanner = find_program(
  dependency('wayland-scanner', native: true).get_variable('wayland_scanner'),
)
wayland_protocols = dependency('wayland-protocols', version: '>=1.48').get_variable('pkgdatadir')
wlr_protocols = dependency('wlr-protocols').get_variable('pkgdatadir')

# Protocols for all parts. Code that nobody uses does not end up in a program.
protocol_files = [
  wayland_protocols / 'stable/linux-dmabuf/linux-dmabuf-v1.xml',
  wayland_protocols / 'stable/viewporter/viewporter.xml',
  wayland_protocols / 'stable/xdg-shell/xdg-shell.xml',
  wayland_protocols / 'staging/cursor-shape/cursor-shape-v1.xml',
  wayland_protocols / 'staging/ext-background-effect/ext-background-effect-v1.xml',
  wayland_protocols / 'staging/ext-data-control/ext-data-control-v1.xml',
  wayland_protocols / 'staging/ext-foreign-toplevel-list/ext-foreign-toplevel-list-v1.xml',
  wayland_protocols / 'staging/ext-idle-notify/ext-idle-notify-v1.xml',
  wayland_protocols / 'staging/ext-image-capture-source/ext-image-capture-source-v1.xml',
  wayland_protocols / 'staging/ext-image-copy-capture/ext-image-copy-capture-v1.xml',
  wayland_protocols / 'staging/ext-session-lock/ext-session-lock-v1.xml',
  wayland_protocols / 'staging/ext-workspace/ext-workspace-v1.xml',
  wayland_protocols / 'staging/fractional-scale/fractional-scale-v1.xml',
  wayland_protocols / 'staging/single-pixel-buffer/single-pixel-buffer-v1.xml',
  wayland_protocols / 'staging/xdg-activation/xdg-activation-v1.xml',
  wayland_protocols / 'unstable/idle-inhibit/idle-inhibit-unstable-v1.xml',
  wayland_protocols / 'unstable/text-input/text-input-unstable-v3.xml',
  wayland_protocols / 'unstable/xdg-decoration/xdg-decoration-unstable-v1.xml',
  wayland_protocols / 'unstable/xdg-output/xdg-output-unstable-v1.xml',
  wlr_protocols / 'unstable/wlr-data-control-unstable-v1.xml',
  wlr_protocols / 'unstable/wlr-foreign-toplevel-management-unstable-v1.xml',
  wlr_protocols / 'unstable/wlr-layer-shell-unstable-v1.xml',
  wlr_protocols / 'unstable/wlr-output-power-management-unstable-v1.xml',
]
protocol_headers = []
protocol_code = []
foreach file : protocol_files
  name = fs.stem(file)
  protocol_headers += custom_target(name + '-client-header', input: file,
    output: name + '-client.h',
    command: [wayland_scanner, 'client-header', '@INPUT@', '@OUTPUT@'],
  )
  protocol_code += custom_target(name + '-code', input: file, output: name + '-protocol.c',
    command: [wayland_scanner, 'private-code', '@INPUT@', '@OUTPUT@'],
  )
endforeach

protocols = declare_dependency(
  sources: protocol_headers,
  link_with: static_library('minnow-protocols', protocol_code, 'tablet.c', dependencies: wayland_client),
  dependencies: wayland_client,
)

wayland = declare_dependency(
  include_directories: include,
  link_with: static_library('minnow-wayland',
    'activation.cpp', 'capture.cpp', 'clipboard.cpp', 'connection.cpp', 'cursor_image.cpp', 'geometry.cpp',
    'idle.cpp', 'keep_awake.cpp', 'keyboard.cpp', 'layer_window.cpp', 'monitor_power.cpp', 'output.cpp', 'popup.cpp', 'seat.cpp',
    'session_lock.cpp', 'shared_memory.cpp', 'toplevel.cpp', 'window.cpp',
    dependencies: [base, protocols, xkbcommon],
    include_directories: include,
  ),
  dependencies: [base, protocols],
)
