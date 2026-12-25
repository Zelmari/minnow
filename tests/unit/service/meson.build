foreach name : ['battery', 'bus', 'power']
  test(name, executable('test-' + name, name + '_test.cpp', dependencies: [service, gtest]),
    suite: 'unit', timeout: 120,
  )
endforeach
