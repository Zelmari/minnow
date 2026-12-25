# Tests for src/ui.
foreach name : ['animate', 'edit_buffer', 'entry', 'input', 'layout', 'paint', 'pictures', 'props', 'scroll', 'tree']
  test('ui-' + name, executable('test-ui-' + name, name + '_test.cpp',
    dependencies: [ui, gtest, picture]),
    suite: 'unit', timeout: 120,
  )
endforeach
