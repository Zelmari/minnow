# Unicode's own tests, see tests/data/unicode.
unicode_tests = custom_target('unicode-tests',
  input: files(
    '../../data/unicode/BidiCharacterTest.txt.xz',
    '../../data/unicode/BidiTest.txt.xz',
    '../../data/unicode/GraphemeBreakTest.txt.xz',
    '../../data/unicode/LineBreakTest.txt.xz',
    '../../data/unicode/WordBreakTest.txt.xz',
  ),
  output: ['BidiCharacterTest.txt', 'BidiTest.txt', 'GraphemeBreakTest.txt', 'LineBreakTest.txt',
    'WordBreakTest.txt'],
  command: [python, files('unpack.py'), '@OUTDIR@', '@INPUT@'],
  build_by_default: true,
)
fonts = '-DFONTS="@0@"'.format(meson.current_source_dir() / '../../data/fonts')
foreach name : ['unicode', 'bidi', 'fuzz']
  test(name, executable('test-' + name, name + '_test.cpp', dependencies: [text, gtest],
      cpp_args: ['-DUNICODE_TESTS="@0@"'.format(meson.current_build_dir()), fonts]),
    depends: unicode_tests, suite: 'unit', timeout: 120)
endforeach
test('text-layout', executable('test-text-layout', 'layout_test.cpp', dependencies: [text, gtest]),
  suite: 'unit')
test('text-font', executable('test-text-font', 'font_test.cpp', dependencies: [text, gtest]),
  suite: 'unit')
test('text-glyphs', executable('test-text-glyphs', 'glyphs_test.cpp', dependencies: [text, gtest],
    cpp_args: fonts),
  suite: 'unit')

pangocairo = dependency('pangocairo')
test('pango', executable('test-pango', 'pango_test.cpp', dependencies: [text, gtest, pangocairo]),
  suite: 'unit')
