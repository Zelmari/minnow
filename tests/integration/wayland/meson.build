test('wayland-desktop',
  executable('test-wayland-desktop', 'desktop_test.cpp', libwayland_leak,
    dependencies: [test_desktop, wayland, gtest],
  ),
  suite: 'integration',
  timeout: 180,
)
