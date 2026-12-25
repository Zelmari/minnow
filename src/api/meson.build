# C++ interfaces for the modules described in api/, see docs/adding-a-module.md.
api_modules = [
  'minnow',
  'time',
  'ui',
]

generate_api = files('../../tools/generate-api')
generate_api_parts = files('../../tools/api/cpp.py', '../../tools/api/model.py',
  '../../tools/api/properties.py', '../../tools/api/words.py')
api_descriptions = []
api_header_names = []
foreach name : api_modules
  api_descriptions += files('../../api' / name + '.toml')
  api_header_names += name + '.hpp'
endforeach
api_headers = custom_target('api-interfaces',
  input: api_descriptions,
  output: api_header_names,
  command: [python, generate_api, '--interfaces', '@OUTDIR@'],
  depend_files: [generate_api_parts, files('../ui/props.def', '../ui/props.cpp')],
)
api = declare_dependency(sources: api_headers, include_directories: include, dependencies: base)
