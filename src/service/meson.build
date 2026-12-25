yyjson = dependency('yyjson')
service_library = static_library(
  'minnow-service',
  'settings.cpp',
  include_directories: include,
  dependencies: [base, yyjson],
)
service = declare_dependency(
  include_directories: include,
  dependencies: [base, yyjson],
  link_with: service_library,
)
