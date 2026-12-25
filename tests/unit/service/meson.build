foreach name : ['airplane', 'battery', 'bus', 'power', 'settings']
  test(name, executable('test-' + name, name + '_test.cpp', dependencies: [service, gtest]),
    suite: 'unit', timeout: 120,
  )
endforeach
