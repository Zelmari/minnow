# Tests with real compositors, which run without a screen and in a folder of
# their own. Compositors that are not installed are skipped.
real_compositor = static_library('real-compositor', 'compositor.cpp',
  dependencies: [base, gtest], include_directories: include_directories('..'),
)
foreach name : ['desktop', 'clipboard']
  test(name, executable('test-integration-' + name, name + '_test.cpp',
      dependencies: [desktop, gtest], link_with: real_compositor,
      include_directories: include_directories('..')),
    suite: 'integration', timeout: 300, is_parallel: false,
  )
endforeach
subdir('wayland')
subdir('shell')
subdir('gpu')
subdir('lock')
