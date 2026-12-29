# Tests for src/ui.
foreach name : ['animate', 'defaults', 'edit_buffer', 'effects', 'entry', 'input', 'layout', 'paint', 'parts', 'pictures', 'props', 'scroll']
  test('ui-' + name, executable('test-ui-' + name, name + '_test.cpp',
    dependencies: [ui, gtest, picture]),
    suite: 'unit', timeout: 120,
  )
endforeach

# Draws and compares thousands of pictures. So the test's own canvas is always
# optimized, and it runs in parts at the same time.
ui_tree = executable('test-ui-tree', 'tree_test.cpp', dependencies: [ui, gtest, picture],
  override_options: 'optimization=2')
foreach part : ['0', '1', '2', '3']
  test('ui-tree-' + part, ui_tree, suite: 'unit', timeout: 120,
    env: {'GTEST_TOTAL_SHARDS': '4', 'GTEST_SHARD_INDEX': part},
  )
endforeach
