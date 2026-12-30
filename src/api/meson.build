# C++ interfaces for the modules described in api/, see docs/adding-a-module.md.
api_modules = [
  'admin',
  'apps',
  'audio',
  'battery',
  'bluetooth',
  'brightness',
  'clipboard',
  'files',
  'idle',
  'lock',
  'media',
  'minnow',
  'monitors',
  'network',
  'notifications',
  'power',
  'process',
  'settings',
  'system',
  'time',
  'tray',
  'ui',
  'windows',
  'workspaces',
  'lock_screen',
]

generate_api = files('../../tools/generate-api')
# Everything it reads apart from the descriptions.
generate_api_parts = files('../../tools/api/cpp.py', '../../tools/api/defaults.py',
  '../../tools/api/docs.py', '../../tools/api/examples.py', '../../tools/api/model.py',
  '../../tools/api/properties.py', '../../tools/api/words.py', '../ui/defaults.toml',
  '../ui/props.cpp', '../ui/props.def')
# Pages with Lua code that a test runs.
doc_pages = files('../../README.md', '../../share/minnow/AGENTS.md')
foreach page : ['adding-a-module', 'architecture', 'drawing', 'files', 'layout', 'lock-screen', 'example-configs', 'styling', 'values']
  doc_pages += files('../../docs' / page + '.md')
endforeach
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
  depend_files: generate_api_parts,
)
api = declare_dependency(sources: api_headers, include_directories: include, dependencies: base)
