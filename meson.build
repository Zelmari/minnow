project(
  'minnow',
  'c',
  'cpp',
  version: '1.1.0',
  license: 'MIT',
  license_files: 'LICENSE',
  meson_version: '>=1.3.0',
  default_options: [
    'c_std=c17', 'cpp_std=c++23', 'warning_level=3', 'werror=true', 'wrap_mode=nodownload',
    'default_library=static',
    # The names and descriptions of all classes would cost memory in every process.
    'cpp_rtti=false',
  ],
)

if host_machine.system() != 'linux'
  error('Minnow requires Linux.')
endif

# Existing build folders keep the value they were made with.
if 'undefined' in get_option('b_sanitize')
  if not get_option('cpp_rtti')
    warning('Casts between classes are not checked. Turn it on with meson configure -Dcpp_rtti=true')
  endif
elif get_option('cpp_rtti')
  warning('Minnow uses more memory than it needs. Change it with meson configure -Dcpp_rtti=false')
endif

cpp = meson.get_compiler('cpp')
# Unused code and symbols cost memory in every process.
add_project_arguments('-fvisibility=hidden', '-ffunction-sections', '-fdata-sections',
  language: ['c', 'cpp'])
# GCC puts tables of 32 bytes and more at addresses that are multiples of 32, which leaves gaps in
# the pages that the loader writes into. Only for the build that users get, which clang-tidy does
# not read.
align = get_option('optimization') == '3' ? cpp.get_supported_arguments('-malign-data=abi') : []
add_project_arguments(align, language: ['c', 'cpp'])
add_project_link_arguments(align, language: ['c', 'cpp'])
# So does fast code that hardly ever runs. Only what draws is worth it, and asks
# for it by itself.
if get_option('optimization') == '3'
  add_project_arguments('-Os', language: ['c', 'cpp'])
endif
add_project_link_arguments('-Wl,--gc-sections', '-Wl,-z,relro,-z,now', language: ['c', 'cpp'])
# With link-time optimization the code is compiled again while linking, and only with these there
# the linker can drop the tables and functions that nothing uses.
add_project_link_arguments('-ffunction-sections', '-fdata-sections', language: ['c', 'cpp'])
# A twentieth of the size for the list of addresses that the loader has to write at start.
add_project_link_arguments(cpp.get_supported_link_arguments('-Wl,-z,pack-relative-relocs'),
  language: ['c', 'cpp'])

include = include_directories('src')
python = find_program('python3')
gtest = dependency('gtest', main: true, required: get_option('tests'))

subdir('src')
# What minnow doc and minnow init read, and type hints for editors. In the repository, guide is a
# link to docs.
install_subdir('share/minnow', install_dir: get_option('datadir'), exclude_files: 'guide')
install_data('docs/values.md', 'docs/drawing.md', 'docs/layout.md', 'docs/styling.md', 'docs/files.md',
  'docs/example-configs.md', install_dir: get_option('datadir') / 'minnow' / 'guide')
configure_file(input: 'data/minnow.service.in', output: 'minnow.service',
  configuration: {'bindir': get_option('prefix') / get_option('bindir')},
  install_dir: get_option('datadir') / 'systemd' / 'user',
)
if get_option('tests').allowed() and gtest.found()
  subdir('tests')
endif
