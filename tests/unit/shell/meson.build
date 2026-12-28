# These talk to a compositor inside the test program.
foreach name : ['windows', 'popups', 'reload', 'control', 'mistakes', 'modules', 'activation', 'services', 'start', 'idle']
  test('shell-' + name,
    executable('test-shell-' + name, name + '_test.cpp', libwayland_leak,
      dependencies: [shell, test_compositor, xkbcommon, systemd, gtest],
      cpp_args: '-DMINNOW="@0@"'.format(minnow.full_path()),
    ),
    depends: minnow,
    suite: 'unit',
    timeout: 120,
  )
endforeach
test('shell-restart',
  executable('test-shell-restart', 'restart_test.cpp',
    dependencies: [base, test_compositor, gtest],
    cpp_args: '-DMINNOW="@0@"'.format(minnow.full_path()),
  ),
  depends: minnow,
  suite: 'unit',
)
# Runs the recipe in docs/recipes.md.
test('shell-levels',
  executable('test-shell-levels', 'levels_test.cpp', script_examples, libwayland_leak,
    include_directories: include_directories('../script'),
    dependencies: [shell, test_compositor, xkbcommon, gtest],
    cpp_args: ['-DMINNOW="@0@"'.format(minnow.full_path()),
      '-DMINNOW_IMAGE="@0@"'.format(minnow_image.full_path())],
  ),
  depends: [minnow, minnow_image],
  suite: 'unit',
  timeout: 120,
)
test('shell-ending',
  executable('test-shell-ending', 'ending_test.cpp', dependencies: [shell, gtest]),
  suite: 'unit',
)
test('shell-shot',
  executable('test-shell-shot', 'shot_test.cpp', dependencies: [shell, libpng, gtest],
    cpp_args: ['-DMINNOW_IMAGE="@0@"'.format(minnow_image.full_path()),
      '-DMINNOW_STARTER="@0@"'.format(meson.project_source_root() / 'share/minnow/starter')]),
  depends: minnow_image,
  suite: 'unit',
)
