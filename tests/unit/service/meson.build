foreach name : ['airplane', 'battery', 'bluetooth', 'bus', 'markup', 'media', 'network', 'notifications', 'power', 'settings', 'tray']
  test(name, executable('test-' + name, name + '_test.cpp', dependencies: [service, gtest]),
    suite: 'unit', timeout: 120,
  )
endforeach
