foreach name : ['loop', 'process']
  test(name, executable('test-' + name, name + '_test.cpp', dependencies: [base, gtest]),
    suite: 'unit')
endforeach
