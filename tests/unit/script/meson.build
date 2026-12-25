# A module that only exists for tests, and the example in docs/adding-a-module.md.
subdir('api')
test_lamp = declare_dependency(
  sources: test_api[0],
  include_directories: include_directories('.'),
  dependencies: script,
  link_with: static_library('test-lamp', 'lamp.cpp', test_api,
    include_directories: include_directories('.'), dependencies: script),
)
foreach name : ['engine', 'binding', 'state']
  test('script-' + name,
    executable('test-script-' + name, name + '_test.cpp', dependencies: [test_lamp, gtest]),
    suite: 'unit',
  )
endforeach
