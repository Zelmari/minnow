# Modules that only exist for tests. The lamp is the example in docs/adding-a-module.md.
subdir('api')
test_lamp = declare_dependency(
  sources: [test_api[0], test_api[1]],
  include_directories: [include_directories('.'), test_include],
  dependencies: script,
  link_with: static_library('test-lamp', 'lamp.cpp', test_api,
    include_directories: include_directories('.'), dependencies: script),
)
foreach name : [
  'admin',
  'binding',
  'check',
  'computer',
  'defaults',
  'desktop',
  'engine',
  'memory',
  'parts',
  'password',
  'services',
  'shelf',
  'state',
  'time',
  'tooltip',
  'ui',
]
  program = executable('test-script-' + name, name + '_test.cpp',
    dependencies: [test_lamp, systemd, gtest])
  test('script-' + name, program, suite: 'unit', timeout: 120)
  if name in ['admin', 'services'] and dbus_broker.found()
    test('script-' + name + '-broker', program, suite: 'unit', env: ['MINNOW_TEST_BROKER=1'])
  endif
endforeach
test('script-clipboard',
  executable('test-script-clipboard', 'clipboard_test.cpp',
    dependencies: [test_lamp, desktop, gtest, test_compositor],
  ),
  suite: 'unit',
)

# Runs all Lua code in the docs.
script_examples = custom_target('script-examples',
  input: api_descriptions,
  output: 'examples.cpp',
  command: [python, generate_api, '--examples', '@OUTPUT@'],
  depend_files: [generate_api_parts, doc_pages],
)
test('docs-examples',
  executable('test-docs-examples', 'examples_test.cpp', script_examples,
    include_directories: include_directories('.'), dependencies: [script, gtest]),
  suite: 'docs', timeout: 120,
)
test('script-doc',
  executable('test-script-doc', 'doc_test.cpp', dependencies: [script, gtest],
    cpp_args: '-DMINNOW_DATA="' + meson.project_source_root() / 'share/minnow' + '"'),
  suite: 'unit',
)
# Runs the example config in docs/example-configs.md too.
script_notifications = executable('test-script-notifications', 'notifications_test.cpp', script_examples,
  include_directories: include_directories('.'), dependencies: [test_lamp, systemd, gtest])
test('script-notifications', script_notifications, suite: 'unit')
if dbus_broker.found()
  test('script-notifications-broker', script_notifications, suite: 'unit',
    env: ['MINNOW_TEST_BROKER=1'],
  )
endif
# To look at the windows of a config, see the top of the file.
executable('draw-config', 'draw_config.cpp', dependencies: [script, text, picture, gtest])
