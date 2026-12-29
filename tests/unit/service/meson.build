# They pretend to be the other programs on a bus, with libsystemd itself.
without_bus = ['apps', 'desktop_entry', 'markup', 'settings', 'system']
foreach name : ['admin', 'airplane', 'app_scope', 'apps', 'battery', 'bluetooth', 'bluetooth_agent', 'brightness', 'bus', 'desktop_entry', 'markup', 'media',
    'network', 'notifications', 'power', 'settings', 'system', 'tray']
  program = executable('test-' + name, name + '_test.cpp',
    include_directories: test_include, dependencies: [service, systemd, gtest])
  test(name, program, suite: 'unit', timeout: 120)
  if dbus_broker.found() and name not in without_bus
    test(name + '-broker', program, suite: 'unit', timeout: 120, env: ['MINNOW_TEST_BROKER=1'])
  endif
endforeach

# Needs no bus.
test('polkit-helper',
  executable('test-polkit-helper', 'polkit_helper_test.cpp', dependencies: [service, systemd, gtest]),
  suite: 'unit',
)
fake_sound_card = executable(
  'fake-sound-card',
  'fake_sound_card.cpp',
  dependencies: dependency('libpipewire-0.3').as_system(),
  override_options: 'warning_level=2',
)
test(
  'audio',
  executable('test-audio', 'audio_test.cpp', dependencies: [service, gtest]),
  env: {'FAKE_SOUND_CARD': fake_sound_card.full_path()},
  depends: fake_sound_card,
  timeout: 120,
  suite: 'unit',
)

fake_lock = executable('fake-lock', '../../support/fake_lock.cpp', dependencies: base)
lock_program = executable('test-lock-module', 'lock_test.cpp',
  include_directories: test_include, dependencies: [service, systemd, gtest],
  cpp_args: '-DMINNOW_FAKE_LOCK_PROGRAM="@0@"'.format(fake_lock.full_path()))
test('lock-module', lock_program, depends: fake_lock, suite: 'unit', timeout: 120)
if dbus_broker.found()
  test('lock-module-broker', lock_program, depends: fake_lock, suite: 'unit', timeout: 120,
    env: ['MINNOW_TEST_BROKER=1'])
endif
