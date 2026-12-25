shell = declare_dependency(
  include_directories: include,
  dependencies: [script, control_protocol],
  link_with: static_library('minnow-shell',
    'config.cpp',
    'config_scene.cpp',
    'config_view.cpp',
    'convert.cpp',
    'notice.cpp',
    'pictures.cpp',
    'scene.cpp',
    'tooltip.cpp',
    'view.cpp',
    'windows.cpp',
    include_directories: include,
    dependencies: [script, control_protocol],
  ),
)
minnow = executable('minnow', 'main.cpp', dependencies: base, install: true)
