# Speed. Run them by hand from a release build, or with meson test --benchmark.
benchmark('paint', executable('bench-paint', 'paint_bench.cpp',
  dependencies: [paint, cairo_canvas], link_with: portable_kernels))
benchmark('ui', executable('bench-ui', 'ui_bench.cpp', dependencies: [ui]))
