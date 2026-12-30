yyjson = dependency('yyjson', version: '>=0.10')
control_protocol = declare_dependency(
  include_directories: include,
  link_with: static_library('minnow-control-protocol', 'protocol.cpp',
    include_directories: include, dependencies: [base, yyjson]),
  dependencies: [base, yyjson],
)
minnowctl = executable('minnowctl', 'main.cpp', dependencies: [base, control_protocol],
  cpp_args: '-DMINNOW_VERSION="@0@"'.format(meson.project_version()),
  install: true)
