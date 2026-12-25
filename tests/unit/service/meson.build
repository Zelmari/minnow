foreach name : ['settings']
  test(name, executable('test-' + name, name + '_test.cpp', dependencies: [service, gtest]),
    suite: 'unit')
endforeach
