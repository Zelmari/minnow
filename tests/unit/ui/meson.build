# Tests for src/ui.
foreach name : ['props']
  test('ui-' + name, executable('test-ui-' + name, name + '_test.cpp', dependencies: [ui, gtest]),
    suite: 'unit',
  )
endforeach
