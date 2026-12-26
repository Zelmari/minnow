# Only its headers are needed. The program loads librsvg when it meets an SVG file.
rsvg = dependency('librsvg-2.0', version: '>=2.52').partial_dependency(compile_args: true)

image_program = declare_dependency(
  include_directories: include,
  link_with: static_library('minnow-image-parts', 'bitmap.cpp', 'decode.cpp', 'disk_cache.cpp',
    'drive.cpp', 'icon_theme.cpp', 'sandbox.cpp', 'svg.cpp', 'turn.cpp',
    include_directories: include,
    dependencies: [image, rsvg, dependency('libpng'), dependency('libturbojpeg'),
      dependency('libwebp'), dependency('libwebpdemux')],
  ),
  dependencies: [image, dependency('libpng'), dependency('libturbojpeg'), dependency('libwebp'),
    dependency('libwebpdemux')],
)
minnow_image = executable('minnow-image', 'main.cpp',
  dependencies: image_program,
  install: true,
  install_dir: get_option('libexecdir') / 'minnow',
)
