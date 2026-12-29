# FreeType brings it along anyway.
zlib = dependency('zlib')
shell = declare_dependency(
  include_directories: include,
  dependencies: [script, desktop, gpu, control_protocol, zlib],
  link_with: static_library('minnow-shell',
    'activation.cpp',
    'config.cpp',
    'config_scene.cpp',
    'config_view.cpp',
    'control.cpp',
    'convert.cpp',
    'ending.cpp',
    'graphics.cpp',
    'notice.cpp',
    'overlap.cpp',
    'pictures.cpp',
    'placement.cpp',
    'reload.cpp',
    'scene.cpp',
    'shell.cpp',
    'shot.cpp',
    'tooltip.cpp',
    'view.cpp',
    'window_pictures.cpp',
    'windows.cpp',
    include_directories: include,
    dependencies: [script, desktop, gpu, control_protocol, zlib],
  ),
)
minnow_main = files('main.cpp')
minnow_args = ['-DMINNOW_VERSION="@0@"'.format(meson.project_version()),
  '-DMINNOW_LOCK="@0@"'.format(get_option('prefix') / get_option('bindir') / 'minnow-lock'),
  '-DMINNOW_DATA_FOLDER="@0@"'.format(get_option('prefix') / get_option('datadir') / 'minnow')]
minnow = executable('minnow', minnow_main,
  dependencies: shell,
  cpp_args: minnow_args,
  install: true,
)
