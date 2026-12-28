"""Installs the programs into a temporary folder and looks at their permissions."""

import os
import stat
import subprocess
import sys
import tempfile

# Nobody but root may read these, because they get to see the password.
closed = {"minnow-auth", "minnow-lock"}

with tempfile.TemporaryDirectory() as folder:
    subprocess.run(["meson", "install", "-C", sys.argv[1], "--no-rebuild", "--quiet",
                    "--tags", "runtime", "--destdir", folder], check=True)
    modes = {name: stat.S_IMODE(os.stat(os.path.join(path, name)).st_mode)
             for path, _, names in os.walk(folder) for name in names}
print({name: oct(mode) for name, mode in modes.items()})
if not closed <= modes.keys():
    sys.exit("a program is missing")
if any(modes[name] != 0o711 for name in closed):
    sys.exit("a program can be read, or not be started")
