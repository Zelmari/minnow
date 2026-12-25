test('image', executable('test-image', 'pixels_test.cpp', dependencies: [image, gtest]),
  suite: 'unit')
test('image-program', executable('test-image-program', 'icon_theme_test.cpp',
    dependencies: [image_program, dependency('libpng'), gtest],
  ),
  suite: 'unit',
)
