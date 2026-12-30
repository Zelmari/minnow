# Compositors

Minnow is made for Seaside, but it only needs standard Wayland protocols, so it works with other compositors too. This page says what was tried on niri and Hyprland, and what they cannot do. How to start Minnow with each of them is in the [README](../README.md#start-it-with-your-desktop), and keys are in [Keys, and starting with the session](example-configs.md#keys-and-starting-with-the-session).

## What works

Tried with niri 26.04 and Hyprland 0.57.2, with configs made of the [example configs](example-configs.md).

| | niri | Hyprland |
|---|---|---|
| Bars at every edge, and room for them | works | works |
| Several monitors | not tried | works |
| A monitor unplugged | not tried | works |
| A monitor plugged in again | not tried | not tried, see below |
| Scales, also 1.25 and 1.5 | works | works |
| Popups: a click elsewhere and Escape close them | works | works |
| Typing in popups, and the keys going back to the window | works | works |
| Tooltips | works | works |
| Window list: focus, close, maximize, fullscreen, move to a workspace | works | works |
| Minimizing a window | compositor can't | compositor can't |
| Still pictures of windows | offered from niri 26.12 on, not tried | not tried |
| Workspaces, and switching them | works | works |
| Notifications | Minnow's fault, fixed | works |
| Popups for volume and brightness | works, without sound | works |
| Bars behind fullscreen windows | works | works |
| The lock screen | works | works |
| Reloading the config | works | works |
| The compositor ends | works | works |

- **Notifications on niri** took the keyboard from the window you were typing in, because niri gives the keyboard to every new window that may have it when clicked. Minnow now allows that only after the window has appeared.
- **Several monitors on niri** were not tried, because niri ran inside another compositor, where it has only one monitor.
- **A monitor plugged in again** was not seen by Hyprland in the virtual machine that it was tried in. Minnow shows its bars again as soon as the compositor tells about a monitor.
- **Brightness** was not tried on either, because there was no screen whose light can change. On niri there was no sound either, so only the window of the popup was tried.
- **Minimizing:** neither compositor lets other programs minimize a window. Ask [`windows.supports("minimize")`](reference/windows.md) before you show a button for it.
- **When the compositor ends**, Minnow tries once more to connect, and then ends too.
- **The lock screen on Hyprland** stays locked when a monitor is unplugged, and the password still unlocks it.

## Differences to know

- **Hyprland** keeps a workspace on the monitor where it was made, and starts with one workspace on each monitor. [`workspaces.on(monitor)`](reference/workspaces.md) lists only those of that monitor.
- **Hyprland** draws its own messages over everything for a few seconds, for example when it was started without `start-hyprland`.
- **niri** has no empty workspaces in between: there is always exactly one empty workspace at the end.
