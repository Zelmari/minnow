subdir('support')
subdir('pictures')
# Tests of services also run with this one, which many systems use.
dbus_broker = find_program('dbus-broker-launch', required: false)
subdir('unit')
subdir('bench')
subdir('budget')
test('docs-up-to-date', python, args: [generate_api, '--docs', '--check'], suite: 'docs')
test('installed-programs', python, args: [files('installed_programs.py'), meson.project_build_root()],
  depends: [minnow, minnowctl, minnow_image, minnow_auth, minnow_lock], suite: 'unit')
subdir('integration')
subdir('vm')
