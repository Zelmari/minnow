# Only linked by tests. Minnow loads it with the first bus, see systemd.hpp.
systemd = dependency('libsystemd')
systemd_headers = systemd.partial_dependency(compile_args: true, includes: true)
yyjson = dependency('yyjson')
# Only the headers of PipeWire: the library is loaded when a config uses sound.
# They need GNU extensions, which the highest warning level refuses.
pipewire = dependency('libpipewire-0.3').partial_dependency(compile_args: true, includes: true)
audio_library = static_library(
  'minnow-audio',
  'audio.cpp',
  'pipewire.cpp',
  include_directories: include,
  dependencies: [base, pipewire.as_system()],
  override_options: 'warning_level=2',
)
service_library = static_library(
  'minnow-service',
  'admin.cpp',
  'admin_module.cpp',
  'airplane.cpp',
  'app_scope.cpp',
  'app_search.cpp',
  'apps.cpp',
  'apps_module.cpp',
  'audio_module.cpp',
  'battery.cpp',
  'battery_module.cpp',
  'bluetooth.cpp',
  'bluetooth_agent.cpp',
  'bluetooth_module.cpp',
  'brightness.cpp',
  'brightness_module.cpp',
  'bus.cpp',
  'bus_properties.cpp',
  'desktop_entry.cpp',
  'device_events.cpp',
  'files_module.cpp',
  'lock_module.cpp',
  'markup.cpp',
  'media.cpp',
  'media_module.cpp',
  'menu.cpp',
  'network.cpp',
  'network_module.cpp',
  'notifications.cpp',
  'polkit_helper.cpp',
  'power.cpp',
  'power_module.cpp',
  'process_module.cpp',
  'screen_lock.cpp',
  'session_requests.cpp',
  'settings.cpp',
  'settings_module.cpp',
  'system.cpp',
  'system_module.cpp',
  'systemd.cpp',
  'tray.cpp',
  'wifi.cpp',
  include_directories: include,
  dependencies: [base, image, api, systemd_headers, yyjson],
  cpp_args: '-DMINNOW_VERSION="@0@"'.format(meson.project_version()),
)
service = declare_dependency(
  include_directories: include,
  dependencies: [base, image, api, systemd_headers, yyjson],
  link_with: [service_library, audio_library],
)
