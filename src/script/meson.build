lua = dependency('lua-minnow', fallback: ['lua', 'lua_dep'])
api_bindings = custom_target('api-bindings',
  input: api_descriptions,
  output: ['bindings.cpp', 'types.hpp'],
  command: [python, generate_api, '--bindings', '@OUTPUT0@'],
  depend_files: generate_api_parts,
)
script_uses = [base, paint, text, image, ui, wayland, desktop, service, api, lua]
script = declare_dependency(
  include_directories: include,
  sources: api_bindings[1],
  dependencies: script_uses,
  link_with: static_library('minnow-script', 'binding.cpp', 'check.cpp', 'defaults.cpp', 'doc.cpp', 'element.cpp', 'engine.cpp',
    'message.cpp', 'minnow.cpp', 'problem.cpp', 'samples.cpp', 'sandbox.cpp', 'state.cpp', 'suggest.cpp', 'text_parts.cpp', 'time.cpp', 'value.cpp', 'watchdog.cpp',
    'window.cpp', 'zone.cpp', api_bindings,
    include_directories: include,
    dependencies: script_uses,
  ),
)
