# Dependency measurements

Throwaway prototypes behind section 2.3 of the design doc. They are written to be measured, not reused.

Build each with `g++ -std=c++23 -O2` plus the library flags from `pkg-config`. Tested with GCC 16.2.1, Cairo 1.18.6, Pango 1.59.0, HarfBuzz 15.2.0, FreeType 2.15.0, Yoga 3.2.2 and librsvg 2.63.5.

| Folder | Compares |
|---|---|
| `mem` | Memory and startup of each text and drawing library |
| `draw` | Our painter against Cairo, PlutoVG and Blend2D |
| `layout` | Our flexbox against Yoga, for speed, memory and matching results |
| `full` | One small shell-like process. `full.cpp` uses the libraries, or our code with `-DOWN`. `mix.cpp` is the chosen mix |
| `svg` | Icons drawn by librsvg (`-DRSVG`), PlutoSVG (`-DPLUTO`) or LunaSVG, with a 2 second limit for each icon |
| `misc` | JSON, keyboard maps, D-Bus and PipeWire |

Link Yoga statically when comparing totals. As a shared library it adds about 0.6 MiB.
