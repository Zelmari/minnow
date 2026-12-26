project('yoga', 'cpp', version: '3.2.2', license: 'MIT', license_files: 'LICENSE',
  meson_version: '>=1.3.0',
  default_options: ['cpp_std=c++20', 'cpp_eh=none', 'cpp_rtti=false', 'warning_level=0',
    'werror=false', 'default_library=static', 'b_ndebug=if-release'],
)

yoga_include = include_directories('.')
small = get_option('optimization') == '3' ? ['-Os'] : []
yoga_dep = declare_dependency(
  include_directories: yoga_include,
  link_with: static_library('yoga',
    'yoga/YGConfig.cpp',
    'yoga/YGEnums.cpp',
    'yoga/YGNode.cpp',
    'yoga/YGNodeLayout.cpp',
    'yoga/YGNodeStyle.cpp',
    'yoga/YGValue.cpp',
    'yoga/algorithm/AbsoluteLayout.cpp',
    'yoga/algorithm/Baseline.cpp',
    'yoga/algorithm/Cache.cpp',
    'yoga/algorithm/CalculateLayout.cpp',
    'yoga/algorithm/FlexLine.cpp',
    'yoga/algorithm/PixelGrid.cpp',
    'yoga/config/Config.cpp',
    'yoga/debug/AssertFatal.cpp',
    'yoga/debug/Log.cpp',
    'yoga/event/event.cpp',
    'yoga/node/LayoutResults.cpp',
    'yoga/node/Node.cpp',
    cpp_args: ['-ffunction-sections', '-fdata-sections'] + small,
    gnu_symbol_visibility: 'hidden',
    include_directories: yoga_include,
  ),
)
