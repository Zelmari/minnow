# C++ interfaces for the modules described in api/, see docs/adding-a-module.md.
api_modules = [
  'apps',
  'audio',
  'battery',
  'bluetooth',
  'brightness',
  'files',
  'media',
  'minnow',
  'network',
  'power',
  'process',
  'settings',
  'system',
  'time',
  'tray',
]

generate_api = files('../../tools/generate-api')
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
  depend_files: generate_api,
)
api = declare_dependency(sources: api_headers, include_directories: include, dependencies: base)
