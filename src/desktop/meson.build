yyjson = dependency('yyjson')
desktop = declare_dependency(
  include_directories: include,
  dependencies: [base, wayland],
  link_with: static_library('minnow-desktop',
    'channel.cpp',
    'compositor.cpp',
    'desktop.cpp',
    'hyprland.cpp',
    'matcher.cpp',
    'niri.cpp',
    'seaside.cpp',
    'sway.cpp',
    dependencies: [base, wayland, yyjson],
  ),
)
