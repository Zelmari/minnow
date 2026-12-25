systemd = dependency('libsystemd')
yyjson = dependency('yyjson')
service_library = static_library(
  'minnow-service',
  'airplane.cpp',
  'battery.cpp',
  'bluetooth.cpp',
  'bus.cpp',
  'bus_properties.cpp',
  'markup.cpp',
  'media.cpp',
  'menu.cpp',
  'network.cpp',
  'power.cpp',
  'settings.cpp',
  'tray.cpp',
  'wifi.cpp',
  include_directories: include,
  dependencies: [base, api, systemd, yyjson],
)
service = declare_dependency(
  include_directories: include,
  dependencies: [base, api, systemd, yyjson],
  link_with: service_library,
)
