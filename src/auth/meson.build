pam = dependency('pam')
# PAM and its modules use the free() of the program.
auth_link_args = '-Wl,--export-dynamic-symbol=free'
minnow_auth = executable('minnow-auth', 'main.cpp',
  include_directories: include,
  dependencies: pam,
  link_args: auth_link_args,
  install: true,
  install_dir: get_option('libexecdir') / 'minnow',
)
install_data('minnow-lock.pam',
  rename: 'minnow-lock',
  install_dir: get_option('sysconfdir') / 'pam.d',
)
