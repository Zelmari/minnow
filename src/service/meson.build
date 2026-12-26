# Only linked by tests. Minnow loads it with the first bus, see systemd.hpp.
systemd = dependency('libsystemd')
systemd_headers = systemd.partial_dependency(compile_args: true, includes: true)
yyjson = dependency('yyjson')
service_library = static_library(
  'minnow-service',
  'admin.cpp',
  'admin_module.cpp',
  'airplane.cpp',
  'battery.cpp',
  'battery_module.cpp',
  'bluetooth.cpp',
  'bluetooth_module.cpp',
  'bus.cpp',
  'bus_properties.cpp',
  'media.cpp',
  'media_module.cpp',
  'menu.cpp',
  'network.cpp',
  'network_module.cpp',
  'polkit_helper.cpp',
  'power.cpp',
  'power_module.cpp',
  'settings.cpp',
  'systemd.cpp',
  'tray.cpp',
  'wifi.cpp',
  include_directories: include,
  dependencies: [base, api, systemd_headers, yyjson],
)
service = declare_dependency(
  include_directories: include,
  dependencies: [base, api, systemd_headers, yyjson],
  link_with: service_library,
)
