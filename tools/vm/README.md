# Test VMs

Two headless Arch VMs for testing Seaside and Minnow in a real login session. They run in VirtualBox, never open a window, and are controlled over SSH that only this computer can reach.

```sh
tools/vm/vm create        # once: installs Arch, then makes VMs 1 and 2
tools/vm/vm start 1
tools/vm/vm seaside 1     # build Seaside, install it and start it on tty1
tools/vm/vm ssh 1 'python3 seaside-tools/session-smoke'
tools/vm/vm shot 1 screen.png 2     # what monitor 2 shows
tools/vm/vm monitor 1 2 off         # unplug monitor 2
tools/vm/vm render 1 gl    # restart Seaside with OpenGL ES, see below
tools/vm/vm save 1        # frees its CPU and memory until the next start
tools/vm/vm reset 1       # back to a clean Arch without Seaside
```

`vm create` needs the official Arch ISO and its `.sig` file in `~/VirtualBox VMs/iso`. It checks the signature first.

**Each VM has** 4 virtual CPUs, 4 GB of memory, two monitors and a disk of up to 30 GB that only takes the space it uses. Both build on the disk of `minnow-base`, so never delete or start that one.

**Effect on the computer**
- Both VMs share cores 12 to 15 at the lowest priority. Builds for them run there too.
- They only use the graphics card after `vm render N gpu`.
- `vm start` refuses while a Steam game is open. Add `--game` for a light test. A VM that uses the graphics card never starts during a game.

**Ways of drawing:** `vm render N MODE` restarts Seaside, which closes its windows. `vm reset` goes back to `cpu`.

| Mode | Drawn by | Use it for |
|---|---|---|
| `cpu` (default) | Seaside's Pixman renderer, no OpenGL | Everything that is not about graphics |
| `gl` | OpenGL ES on the CPU | Blur and the OpenGL ES code |
| `gpu` | OpenGL ES on this computer's graphics card, through VirtualBox | Apps that draw with the GPU, direct scanout |

`gpu` loads `ignore-close-error.c` into Seaside inside the VM. VirtualBox's graphics driver fails a harmless call, and without this wlroots disconnects every app that draws with the GPU.

**What they cannot show:** tearing, variable refresh rate, real frame timing, and the memory use of the real graphics driver. Frames in a VM do not wait for a 60 Hz screen.

**The real graphics driver, without a VM or a window:** Seaside's opt-in tests draw offscreen on the graphics card. Give them an empty `HOME` and `XDG_RUNTIME_DIR` of their own, and leave out `WAYLAND_DISPLAY`, `DISPLAY` and `SEASIDE_SOCKET`.

```sh
SEASIDE_TEST_GLES_RENDER_NODE=/dev/dri/renderD128 meson test -C build part11-gles-blur-parity
build/seaside-part4-fixture viewport-drm /dev/dri/renderD128 gles2     # or vulkan
LD_PRELOAD=./export-failure.so build/seaside-part4-fixture projection-drm /dev/dri/renderD128
```

The last one needs `tests/integration/projection_export_failure.cpp` built as a shared library first.

**Access:** the user is `test`, with `sudo` and no password. The only way in is the key in `~/VirtualBox VMs/minnow-ssh`, made for these VMs alone.
