systemd = dependency('libsystemd')
service_library = static_library(
  'minnow-service',
  'bus.cpp',
  'bus_properties.cpp',
  include_directories: include,
  dependencies: [base, systemd],
)
service = declare_dependency(
  include_directories: include,
  dependencies: [base, systemd],
  link_with: service_library,
)
