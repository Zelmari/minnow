foreach name : ['errand', 'files', 'loop', 'picture', 'process', 'reactive', 'session', 'short_text', 'signal', 'utf8']
  test(name, executable('test-' + name, name + '_test.cpp', dependencies: [base, gtest],
    include_directories: test_include),
    suite: 'unit',
  )
endforeach
