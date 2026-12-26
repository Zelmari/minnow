foreach name : ['channel', 'compositor', 'desktop', 'hyprland', 'matcher', 'niri', 'seaside', 'sway',
  'window_picture']
  test('desktop-' + name,
    executable('test-desktop-' + name, name + '_test.cpp', dependencies: [desktop, gtest]),
    suite: 'unit',
  )
endforeach
foreach name : ['backend', 'capture', 'clipboard']
  test('desktop-' + name,
    executable('test-desktop-' + name, name + '_test.cpp',
      dependencies: [desktop, gtest, test_compositor],
    ),
    suite: 'unit',
  )
endforeach
