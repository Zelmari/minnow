foreach name : [
  'airplane',
  'apps',
  'battery',
  'bluetooth',
  'brightness',
  'bus',
  'desktop_entry',
  'markup',
  'media',
  'network',
  'notifications',
  'power',
  'settings',
  'system',
  'tray',
]
  test(name, executable('test-' + name, name + '_test.cpp', dependencies: [service, gtest]),
    suite: 'unit', timeout: 120,
  )
endforeach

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
