systemd = dependency('libsystemd')
yyjson = dependency('yyjson')
service_library = static_library(
  'minnow-service',
  'airplane.cpp',
  'battery.cpp',
  'battery_module.cpp',
  'bluetooth.cpp',
  'bluetooth_module.cpp',
  'bus.cpp',
  'bus_properties.cpp',
  'markup.cpp',
  'media.cpp',
  'media_module.cpp',
  'menu.cpp',
  'network.cpp',
  'network_module.cpp',
  'notifications.cpp',
  'power.cpp',
  'power_module.cpp',
  'settings.cpp',
  'tray.cpp',
  'wifi.cpp',
  include_directories: include,
  dependencies: [base, image, api, systemd, yyjson],
  cpp_args: '-DMINNOW_VERSION="@0@"'.format(meson.project_version()),
)
service = declare_dependency(
  include_directories: include,
  dependencies: [base, image, api, systemd, yyjson],
  link_with: service_library,
)
