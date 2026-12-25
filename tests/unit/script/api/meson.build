test_api = custom_target('test-api',
  input: files('lamp.toml'),
  output: ['lamp.hpp', 'test_bindings.cpp', 'test_types.hpp'],
  command: [python, generate_api, '--api', '@CURRENT_SOURCE_DIR@', '--interfaces', '@OUTDIR@',
    '--bindings', '@OUTPUT1@', '--types', 'api/test_types.hpp', '--entry-point', 'test_modules'],
  depend_files: generate_api,
)
