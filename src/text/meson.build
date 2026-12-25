text = declare_dependency(
  include_directories: include,
  dependencies: [base, paint],
  link_with: static_library('minnow-text', 'unicode.cpp', 'unicode_data.cpp',
    include_directories: include),
)
