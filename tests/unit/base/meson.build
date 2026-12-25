foreach name : ['files', 'loop', 'picture', 'process', 'reactive', 'signal']
  test(name, executable('test-' + name, name + '_test.cpp', dependencies: [base, gtest]),
    suite: 'unit',
  )
endforeach
