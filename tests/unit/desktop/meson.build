foreach name : ['channel', 'compositor', 'desktop', 'hyprland', 'matcher', 'niri', 'seaside', 'sway']
  test('desktop-' + name,
    executable('test-desktop-' + name, name + '_test.cpp', dependencies: [desktop, gtest]),
    suite: 'unit',
  )
endforeach
test('desktop-backend',
  executable('test-desktop-backend', 'backend_test.cpp',
    dependencies: [desktop, gtest, test_compositor],
  ),
  suite: 'unit',
)
