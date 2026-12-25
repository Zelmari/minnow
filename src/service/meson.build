systemd = dependency('libsystemd')
yyjson = dependency('yyjson')
service_library = static_library(
  'minnow-service',
  'airplane.cpp',
  'battery.cpp',
  'bus.cpp',
  'bus_properties.cpp',
  'media.cpp',
  'network.cpp',
  'power.cpp',
  'settings.cpp',
  'wifi.cpp',
  include_directories: include,
  dependencies: [base, systemd, yyjson],
)
service = declare_dependency(
  include_directories: include,
  dependencies: [base, systemd, yyjson],
  link_with: service_library,
)
