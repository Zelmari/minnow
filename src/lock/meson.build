lock = declare_dependency(
  include_directories: include,
  link_with: static_library('minnow-lock-parts', 'built_in_look.cpp', 'checker.cpp', 'complain.cpp', 'config_look.cpp',
    'screen.cpp', 'supervisor.cpp', 'unlocker.cpp',
    include_directories: include,
    dependencies: [base, paint, text, ui, wayland, script, shell],
  ),
  dependencies: [base, paint, text, ui, wayland, script, shell],
)
minnow_lock = executable('minnow-lock', 'main.cpp',
  dependencies: lock,
  cpp_args: ['-DMINNOW_AUTH="@0@"'.format(
    get_option('prefix') / get_option('libexecdir') / 'minnow' / 'minnow-auth'),
    '-DMINNOW_VERSION="@0@"'.format(meson.project_version())],
  install: true,
  install_mode: 'rwx--x--x', # as for minnow-auth
)

# Takes the program that checks passwords from MINNOW_TEST_AUTH.
if get_option('tests').allowed()
  test_minnow_lock = executable('test-minnow-lock', 'main.cpp',
    dependencies: lock,
    cpp_args: ['-DMINNOW_TEST_LOCK', '-DMINNOW_AUTH="/nowhere/minnow-auth"',
      '-DMINNOW_VERSION="@0@"'.format(meson.project_version())],
    build_by_default: false,
  )
endif
