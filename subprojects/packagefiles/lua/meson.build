project('lua', 'cpp', version: '5.5.1', license: 'MIT', license_files: 'LICENSE',
  default_options: ['cpp_std=c++17', 'warning_level=0', 'werror=false', 'default_library=static'])

# Built as C++, so that Lua errors run destructors on their way out.
lua_arguments = ['-DLUA_USE_POSIX', '-DLUAI_MAXSTACK=200000']
small = get_option('optimization') == '3' ? ['-Os'] : []
# So that the linker can drop what Minnow does not use, such as functions that the sandbox removes.
sections = ['-ffunction-sections', '-fdata-sections']
# Without gaps between tables, as in Minnow.
cpp = meson.get_compiler('cpp')
align = small.length() > 0 ? cpp.get_supported_arguments('-malign-data=abi') : []
lua_dep = declare_dependency(
  include_directories: include_directories('.', 'src', is_system: true),
  compile_args: lua_arguments,
  # With link-time optimization, GCC warns about sizes that Lua never passes on.
  link_with: static_library('lua', 'lua.cpp',
    cpp_args: lua_arguments + small + sections + align,
    include_directories: include_directories('.', 'src'),
    override_options: ['b_lto=false']),
)
