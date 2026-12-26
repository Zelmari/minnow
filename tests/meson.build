subdir('support')
subdir('pictures')
# Tests of services also run with this one, which many systems use.
dbus_broker = find_program('dbus-broker-launch', required: false)
subdir('unit')
subdir('bench')
subdir('budget')
test('docs-up-to-date', python, args: [generate_api, '--docs', '--check'], suite: 'docs')
subdir('integration')
