foreach name : ['channel', 'desktop', 'matcher', 'niri', 'seaside', 'sway']
  test('desktop-' + name,
    executable('test-desktop-' + name, name + '_test.cpp', dependencies: [desktop, gtest]),
    suite: 'unit',
  )
endforeach
