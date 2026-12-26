# They pretend to be the other programs on a bus, with libsystemd itself.
foreach name : ['admin', 'airplane', 'battery', 'bluetooth', 'bus', 'media', 'network', 'power', 'settings', 'tray']
  program = executable('test-' + name, name + '_test.cpp', dependencies: [service, systemd, gtest])
  test(name, program, suite: 'unit', timeout: 120)
  if dbus_broker.found()
    test(name + '-broker', program, suite: 'unit', timeout: 120, env: ['MINNOW_TEST_BROKER=1'])
  endif
endforeach

# Needs no bus.
test('polkit-helper',
  executable('test-polkit-helper', 'polkit_helper_test.cpp', dependencies: [service, systemd, gtest]),
  suite: 'unit',
)
