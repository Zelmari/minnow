# Runs minnow-auth with PAM files and a module of its own, never with those of this computer.
test_auth = executable('test-minnow-auth', '../../../src/auth/main.cpp',
  include_directories: include,
  dependencies: pam,
  link_args: auth_link_args,
  cpp_args: '-DMINNOW_TEST_PAM',
)
pam_actor = shared_module('pam_actor', '../../support/pam_actor.cpp',
  name_prefix: '',
  dependencies: pam,
  include_directories: test_include,
)
test('auth', executable('test-auth', 'auth_test.cpp',
    dependencies: [base, gtest],
    include_directories: test_include,
    cpp_args: ['-DMINNOW_AUTH="@0@"'.format(test_auth.full_path()),
      '-DMINNOW_PAM_ACTOR="@0@"'.format(pam_actor.full_path())],
  ),
  depends: [test_auth, pam_actor],
  suite: 'unit',
)
