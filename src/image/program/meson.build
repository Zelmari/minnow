image_program = declare_dependency(
  include_directories: include,
  link_with: static_library('minnow-image-parts', 'icon_theme.cpp',
    include_directories: include,
    dependencies: image,
  ),
  dependencies: image,
)
