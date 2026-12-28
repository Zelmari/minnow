fake_auth = executable('fake-auth', '../../support/fake_auth.cpp', include_directories: include)
foreach name : ['checker', 'complain', 'config_look', 'screen', 'supervisor', 'unlocker']
  test('lock-' + name, executable('test-lock-' + name, name + '_test.cpp',
      dependencies: [lock, test_compositor, xkbcommon, gtest],
      include_directories: test_include,
      cpp_args: '-DMINNOW_FAKE="@0@"'.format(fake_auth.full_path()),
    ),
    depends: fake_auth,
    suite: 'unit',
  )
endforeach
