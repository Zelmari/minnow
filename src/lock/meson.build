lock = declare_dependency(
  include_directories: include,
  link_with: static_library('minnow-lock-parts', 'checker.cpp', 'unlocker.cpp',
    include_directories: include,
    dependencies: [base, ui, wayland],
  ),
  dependencies: [base, ui, wayland],
)
