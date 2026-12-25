foreach name : ['loop', 'signal', 'reactive', 'process', 'files']
  test(name, executable('test-' + name, name + '_test.cpp', dependencies: [base, gtest]),
    suite: 'unit')
endforeach
