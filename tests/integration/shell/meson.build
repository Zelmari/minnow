test('shell-desktop',
  executable('test-shell-desktop', 'shell_test.cpp',
    dependencies: [test_desktop, gtest],
    cpp_args: ['-DMINNOW="@0@"'.format(minnow.full_path()),
      '-DMINNOWCTL="@0@"'.format(minnowctl.full_path()),
      '-DMINNOW_DATA="@0@"'.format(meson.project_source_root() / 'share' / 'minnow'),
      '-DMINNOW_LOCK="@0@"'.format(test_minnow_lock.full_path()),
      '-DMINNOW_FAKE="@0@"'.format(fake_auth.full_path()),
      '-DMINNOW_IMAGE="@0@"'.format(minnow_image.full_path()),
      '-DMINNOW_VERSION="@0@"'.format(meson.project_version())],
  ),
  depends: [minnow, minnowctl, test_minnow_lock, fake_auth, minnow_image],
  suite: 'integration',
  timeout: 240,
)
# With sanitizers, the leak checker can only tell what the driver leaks while it is
# still loaded. This Minnow keeps it loaded, and leaves out what is known to leak.
effects_minnow = minnow
if 'address' in get_option('b_sanitize')
  effects_minnow = executable('leak-checked-minnow', minnow_main, libwayland_leak, keep_driver,
    dependencies: shell,
    cpp_args: minnow_args,
    build_by_default: false,
  )
endif
test('shell-effects',
  executable('test-shell-effects', 'effects_test.cpp',
    dependencies: [test_desktop, gtest],
    cpp_args: ['-DMINNOW="@0@"'.format(effects_minnow.full_path()),
      '-DMINNOWCTL="@0@"'.format(minnowctl.full_path()),
      '-DMINNOW_DATA="@0@"'.format(meson.project_source_root() / 'share' / 'minnow'),
      '-DMINNOW_LOCK="@0@"'.format(test_minnow_lock.full_path()),
      '-DMINNOW_FAKE="@0@"'.format(fake_auth.full_path()),
      '-DMINNOW_SOFTWARE_GPU="@0@"'.format(software_gpu.full_path())],
  ),
  depends: [effects_minnow, minnowctl, test_minnow_lock, fake_auth, gpu_module, software_gpu,
    pretend_card],
  suite: 'integration',
  timeout: 300,
)
