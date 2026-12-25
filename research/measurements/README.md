# Measurements

Small scripts behind the numbers in Part 2 of the design doc. Run them from this folder. They need LuaJIT, Lua 5.5, Cairo, Pango and a GPU driver.

| Command | Shows |
|---|---|
| `luajit cpu.lua` | Time to redraw bars, popups and full screens on the CPU |
| `luajit unload.lua` | Memory used by the GPU driver, and what stays after shutting it down |
| `lua script-limit.lua`, then `luajit script-limit.lua` | Whether a runaway script can be stopped, and the cost of always checking |
| `python3 stop-script.py` | How fast Lua stops when interrupted only on demand |

`gpu.lua` and `mem.lua` are used by the others. Results depend on the computer and driver.
