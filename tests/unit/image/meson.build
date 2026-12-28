test_image = executable('test-image', 'cache_test.cpp', 'pixels_test.cpp',
  include_directories: test_include,
  dependencies: [image, dependency('libpng'), gtest],
  cpp_args: '-DMINNOW_IMAGE="@0@"'.format(minnow_image.full_path()),
)
# Those with a dead drive wait for ten seconds each.
drives = '*Drive*:*Stuck*:*OwnResult*'
test('image', test_image, args: '--gtest_filter=-' + drives, depends: minnow_image, suite: 'unit',
  timeout: 120)
test('image-drives', test_image, args: '--gtest_filter=' + drives, depends: minnow_image,
  suite: 'unit', timeout: 120)
test('image-program', executable('test-image-program', 'decode_test.cpp', 'disk_cache_test.cpp',
    'icon_theme_test.cpp', 'sandbox_test.cpp',
    include_directories: test_include,
    dependencies: [image_program, dependency('libwebpmux'), gtest],
  ),
  suite: 'unit',
  timeout: 120,
)
