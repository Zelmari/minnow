test('wayland-desktop',
  executable('test-wayland-desktop', 'desktop_test.cpp', libwayland_leak,
    dependencies: [test_desktop, wayland, gtest],
    cpp_args: '-DMINNOW_DEMO="@0@"'.format(bar.full_path()),
  ),
  depends: bar,
  suite: 'integration',
  timeout: 180,
)
