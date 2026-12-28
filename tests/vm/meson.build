# For the checks in a virtual machine, see run.
libsystemd = dependency('libsystemd')
tray_app = executable('tray-app', 'tray_app.cpp', dependencies: [wayland, libsystemd])
dead_drive = executable('dead-drive', 'dead_drive.cpp', dependencies: [base],
  include_directories: test_include)
