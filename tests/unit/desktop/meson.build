foreach name : ['channel']
  test('desktop-' + name,
    executable('test-desktop-' + name, name + '_test.cpp', dependencies: [desktop, gtest]),
    suite: 'unit',
  )
endforeach
