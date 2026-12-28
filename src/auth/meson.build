pam = dependency('pam')
# PAM and its modules use the free() of the program.
auth_link_args = '-Wl,--export-dynamic-symbol=free'
minnow_auth = executable('minnow-auth', 'main.cpp',
  include_directories: include,
  dependencies: pam,
  link_args: auth_link_args,
  install: true,
  # Not readable: the kernel then lets no other program of the user look into it, not
  # even in the moment before it can say so itself.
  install_mode: 'rwx--x--x',
  install_dir: get_option('libexecdir') / 'minnow',
)
install_data('minnow-lock.pam',
  rename: 'minnow-lock',
  install_dir: get_option('sysconfdir') / 'pam.d',
)
