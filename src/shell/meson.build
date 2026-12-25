shell = declare_dependency(
  include_directories: include,
  dependencies: [script, control_protocol],
  link_with: static_library('minnow-shell',
    'convert.cpp',
    'pictures.cpp',
    'scene.cpp',
    'tooltip.cpp',
    'view.cpp',
    include_directories: include,
    dependencies: [script, control_protocol],
  ),
)
minnow = executable('minnow', 'main.cpp', dependencies: base, install: true)
