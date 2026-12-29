foreach name : ['geometry', 'keyboard', 'cursor_image']
  test('wayland-' + name.replace('_', '-'),
    executable('test-wayland-' + name, name + '_test.cpp',
      include_directories: test_include, dependencies: [wayland, xkbcommon, gtest],
    ),
    suite: 'unit',
  )
endforeach

# These talk to a compositor inside the test program.
foreach name : ['connection', 'window', 'input', 'services', 'capture', 'random']
  test('wayland-' + name.replace('_', '-'),
    executable('test-wayland-' + name, name + '_test.cpp', libwayland_leak,
      dependencies: [test_compositor, xkbcommon, gtest],
      include_directories: include_directories('../..'),
    ),
    suite: 'unit',
    timeout: 120,
  )
endforeach
