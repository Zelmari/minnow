# Memory depends on how the program was built, so budgets only count for the
# build that users get.
if get_option('buildtype') == 'release'
  budget = [files('../../tools/measure'), '--budget', files('budget.json'), '--name']
  test('budget-empty', python, args: budget + ['empty', '--', minnow], suite: 'budget',
    is_parallel: false,
  )
  text_memory = executable('text-memory', 'text_memory.cpp', dependencies: text)
  test('budget-text-idle', python, args: budget + ['text', '--', text_memory, 'wait'],
    suite: 'budget', is_parallel: false,
  )
  test('budget-text', text_memory,
    env: ['MALLOC_PERTURB_=0'], suite: 'budget')
endif
