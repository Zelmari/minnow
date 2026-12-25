test_api = custom_target('test-api',
  input: files('lamp.toml', 'shelf.toml'),
  output: ['lamp.hpp', 'shelf.hpp', 'test_bindings.cpp', 'test_types.hpp'],
  command: [python, generate_api, '--api', '@CURRENT_SOURCE_DIR@', '--interfaces', '@OUTDIR@',
    '--bindings', '@OUTDIR@/test_bindings.cpp', '--types', 'api/test_types.hpp', '--entry-point', 'test_modules'],
  depend_files: generate_api_parts,
)
