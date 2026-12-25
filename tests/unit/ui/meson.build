# Tests for src/ui.
foreach name : ['edit_buffer', 'entry', 'input', 'layout', 'paint', 'props']
  test('ui-' + name, executable('test-ui-' + name, name + '_test.cpp', dependencies: [ui, gtest]),
    suite: 'unit',
  )
endforeach
