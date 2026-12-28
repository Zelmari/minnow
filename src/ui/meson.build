# A private copy, so every user has the same layout rules.
yoga = subproject('yoga').get_variable('yoga_dep').as_system()

ui_defaults = custom_target('ui-defaults',
  input: ['defaults.toml', 'props.def', '../../api/ui.toml'],
  output: 'defaults.inc',
  command: [python, generate_api, '--defaults', '@OUTPUT@'],
  depend_files: generate_api_parts,
)

ui = declare_dependency(
  include_directories: include,
  link_with: static_library('minnow-ui',
    'animate.cpp',
    'damage.cpp',
    'defaults.cpp',
    'dump.cpp',
    'edit.cpp',
    'edit_buffer.cpp',
    'effects.cpp',
    'input.cpp',
    'layout.cpp',
    'node.cpp',
    'paint.cpp',
    'props.cpp',
    'scroll.cpp',
    'secret.cpp',
    'tree.cpp',
    'value.cpp',
    ui_defaults,
    include_directories: include,
    dependencies: [base, paint, text, image, yoga],
  ),
  dependencies: [base, paint, text, image],
)
