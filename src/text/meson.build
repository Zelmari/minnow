harfbuzz = dependency('harfbuzz', version: '>=13')
freetype = dependency('freetype2')
# Only a child process loads Fontconfig, see finder.hpp. The raster part of
# HarfBuzz is loaded for the few fonts that need it, see glyphs.cpp.
fontconfig_headers = dependency('fontconfig').partial_dependency(compile_args: true, includes: true)

text = declare_dependency(
  include_directories: include,
  dependencies: [base, paint, harfbuzz, freetype],
  link_with: static_library('minnow-text',
    'bidi.cpp', 'engine.cpp', 'finder.cpp', 'font.cpp', 'glyphs.cpp', 'layout.cpp', 'shaper.cpp',
    'unicode.cpp', 'unicode_data.cpp',
    include_directories: include,
    dependencies: [base, paint, harfbuzz, freetype, fontconfig_headers],
  ),
)
