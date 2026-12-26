foreach name : ['airplane', 'battery', 'bluetooth', 'bus', 'media', 'network', 'power', 'settings', 'tray']
  program = executable('test-' + name, name + '_test.cpp', dependencies: [service, gtest])
  test(name, program, suite: 'unit', timeout: 120)
  if dbus_broker.found()
    test(name + '-broker', program, suite: 'unit', timeout: 120, env: ['MINNOW_TEST_BROKER=1'])
  endif
endforeach
