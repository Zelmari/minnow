#!/usr/bin/env python3
"""Unpack .xz files into a folder: unpack.py FOLDER FILE..."""

import lzma
from pathlib import Path
import sys

for name in sys.argv[2:]:
    path = Path(name)
    (Path(sys.argv[1]) / path.stem).write_bytes(lzma.decompress(path.read_bytes()))
