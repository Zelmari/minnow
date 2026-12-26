test('lock-desktop',
  executable('test-lock-desktop', 'lock_test.cpp', libwayland_leak,
    dependencies: [test_desktop, wayland, gtest],
    cpp_args: [
      '-DMINNOW_LOCK="@0@"'.format(test_minnow_lock.full_path()),
      '-DMINNOW_FAKE="@0@"'.format(fake_auth.full_path()),
    ],
  ),
  depends: [test_minnow_lock, fake_auth],
  suite: 'integration',
  timeout: 300,
)
