# Tests for src/ui.
foreach name : ['animate', 'edit_buffer', 'entry', 'input', 'layout', 'paint', 'props', 'scroll', 'tree']
  test('ui-' + name, executable('test-ui-' + name, name + '_test.cpp', dependencies: [ui, gtest]),
    suite: 'unit',
  )
endforeach
