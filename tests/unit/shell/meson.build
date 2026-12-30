# These talk to a compositor inside the test program.
foreach name : ['windows', 'popups', 'reload', 'control', 'mistakes', 'modules', 'activation', 'services', 'start', 'window_pictures', 'idle']
  test('shell-' + name.replace('_', '-'),
    executable('test-shell-' + name, name + '_test.cpp', libwayland_leak,
      dependencies: [shell, test_compositor, xkbcommon, systemd, gtest],
      cpp_args: fake_args + ['-DMINNOW="@0@"'.format(minnow.full_path()),
        '-DMINNOWCTL="@0@"'.format(minnowctl.full_path())],
    ),
    depends: [minnow, minnowctl, fake_modules],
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
# Runs the example config in docs/example-configs.md.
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
# With a GPU that is only pretended, and with the driver's software renderer.
shell_graphics = executable('test-shell-graphics', 'graphics_test.cpp', script_examples,
  libwayland_leak, keep_driver, include_directories: include_directories('../script'),
  dependencies: [shell, test_compositor, xkbcommon, gtest],
  cpp_args: fake_args + ['-DMINNOW_BUILT_GPU_MODULE="@0@"'.format(gpu_module.full_path())],
)
# The random changes take long, so they run beside the rest. With sanitizers,
# they take more than three minutes.
foreach part : [['shell-graphics', '-*RandomChanges*', 120],
    ['shell-graphics-random', '*RandomChanges*', 600]]
  test(part[0], shell_graphics,
    args: '--gtest_filter=' + part[1],
    depends: [fake_modules, gpu_module],
    suite: 'unit',
    timeout: part[2],
  )
endforeach
