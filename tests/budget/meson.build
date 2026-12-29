# Memory depends on how the program was built, so budgets only count for the
# build that users get.
icons = executable('icons', 'icons.cpp',
  dependencies: [image],
  cpp_args: '-DMINNOW_IMAGE="@0@"'.format(minnow_image.full_path()),
)
script_cost = executable('script-cost', 'script.cpp', dependencies: [script, text])
notifications_cost = executable('notifications-cost', 'notifications.cpp',
  dependencies: [service, systemd, gtest])

# To try it: with-desktop sway bar, or just bar in a Wayland session.
bar = executable('bar', 'bar.cpp',
  dependencies: [gpu],
  cpp_args: '-DGPU_MODULE="@0@"'.format(gpu_module.full_path()),
)

if get_option('buildtype') == 'release'
  budget = [files('../../tools/measure'), '--budget', files('budget.json'), '--name']
  foreach name : ['empty', 'bar']
    test('budget-shell-' + name, with_desktop,
      args: ['sway', python] + budget + ['shell-' + name, '--settle', '4', '--', minnow,
        '--config', meson.current_source_dir() / 'configs' / name],
      suite: 'budget', is_parallel: false,
    )
  endforeach
  # The keeper and the lock screen itself. A good part is the picture that the
  # compositor shows, 3600 KiB on this monitor. After a change there are two for
  # some seconds, so each minute that is watched starts 15 seconds before the clock
  # changes. That is three wakeups: the time, the end of the frame, and letting go
  # of the second picture. One change costs a few milliseconds, which a shared
  # computer sometimes takes much longer for, so the middle of three minutes counts.
  # 'lock-clock' has no config on purpose, which shows the plain lock screen.
  lock_clock = ['--seconds', '60', '--minute-after', '15', '--rounds', '3']
  foreach name, times : {'lock': ['--seconds', '10'], 'lock-clock': lock_clock}
    test('budget-' + name, with_desktop,
      args: ['sway', python] + budget + [name, '--children', '--settle', '20'] + times + [
        '--', test_minnow_lock],
      env: {
        'MINNOW_TEST_AUTH': fake_auth.full_path(),
        'XDG_CONFIG_HOME': meson.current_source_dir() / 'configs' / name,
      },
      depends: fake_auth,
      suite: 'budget', is_parallel: false,
      timeout: 300,
    )
  endforeach
  text_memory = executable('text-memory', 'text_memory.cpp', dependencies: text)
  test('budget-text-idle', python, args: budget + ['text', '--', text_memory, 'wait'],
    suite: 'budget', is_parallel: false,
  )
  test('budget-text', text_memory,
    env: ['MALLOC_PERTURB_=0'], suite: 'budget')
  test('budget-script', python, args: budget + ['script', '--', script_cost, 'idle'],
    suite: 'budget', is_parallel: false,
  )
  test('budget-notifications', python, args: budget + ['notifications', '--', notifications_cost, 'idle'],
    suite: 'budget', is_parallel: false,
  )
  test('budget-icons', python, args: budget + ['icons', '--', icons], suite: 'budget',
    depends: minnow_image,
    is_parallel: false,
  )
  test('budget-bar', with_desktop, args: ['sway', python] + budget + ['bar', '--', bar],
    suite: 'budget',
    is_parallel: false,
  )
endif
