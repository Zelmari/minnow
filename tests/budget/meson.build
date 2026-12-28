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
