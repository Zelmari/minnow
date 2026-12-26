# A private copy, so every user has the same layout rules.
yoga = subproject('yoga').get_variable('yoga_dep').as_system()

ui = declare_dependency(
  include_directories: include,
  link_with: static_library('minnow-ui',
    'animate.cpp',
    'damage.cpp',
    'dump.cpp',
    'edit.cpp',
    'edit_buffer.cpp',
    'input.cpp',
    'layout.cpp',
    'node.cpp',
    'paint.cpp',
    'props.cpp',
    'scroll.cpp',
    'secret.cpp',
    'tree.cpp',
    'value.cpp',
    include_directories: include,
    dependencies: [base, paint, text, image, yoga],
  ),
  dependencies: [base, paint, text, image],
)
