# Tests with real compositors, which run without a screen and in a folder of
# their own. Compositors that are not installed are skipped.
test('desktop', executable('test-integration-desktop', 'compositor.cpp', 'desktop_test.cpp',
    dependencies: [desktop, gtest], include_directories: include_directories('..')),
  suite: 'integration', timeout: 300, is_parallel: false,
)
subdir('wayland')
subdir('shell')
subdir('lock')
