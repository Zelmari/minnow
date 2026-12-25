test('image', executable('test-image', 'pixels_test.cpp', dependencies: [image, gtest]),
  suite: 'unit')
test('image-program', executable('test-image-program', 'decode_test.cpp', 'disk_cache_test.cpp',
    'icon_theme_test.cpp', 'sandbox_test.cpp',
    dependencies: [image_program, dependency('libwebpmux'), gtest],
  ),
  suite: 'unit',
  timeout: 120,
)
